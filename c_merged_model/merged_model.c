// See merged_model.h for API notes.
// This module treats "merge" as creating an ensemble manifest and verifying
// models can be opened via llama.cpp.

#include "merged_model.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// llama.cpp C API
#include "llama.h"

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <process.h>
#  include <windows.h>
typedef struct mm_thread {
  HANDLE h;
  unsigned id;
} mm_thread;
typedef struct mm_thread_start {
  void *(*fn)(void *);
  void *arg;
} mm_thread_start;
static unsigned __stdcall mm_win_thread_trampoline(void *p) {
  mm_thread_start *s = (mm_thread_start *)p;
  void *(*fn)(void *) = s->fn;
  void *arg = s->arg;
  free(s);
  (void)fn(arg);
  return 0;
}
static int mm_thread_create(mm_thread *t, void *(*fn)(void *), void *arg) {
  mm_thread_start *s = (mm_thread_start *)malloc(sizeof(*s));
  if (!s) return -1;
  s->fn = fn;
  s->arg = arg;
  t->h = (HANDLE)_beginthreadex(NULL, 0, mm_win_thread_trampoline, s, 0, &t->id);
  if (!t->h) {
    free(s);
    return -1;
  }
  return 0;
}
static int mm_thread_join(mm_thread *t) {
  if (!t || !t->h) return -1;
  WaitForSingleObject(t->h, INFINITE);
  CloseHandle(t->h);
  t->h = NULL;
  return 0;
}
#else
#  include <pthread.h>
typedef struct mm_thread {
  pthread_t th;
} mm_thread;
static int mm_thread_create(mm_thread *t, void *(*fn)(void *), void *arg) {
  return pthread_create(&t->th, NULL, fn, arg);
}
static int mm_thread_join(mm_thread *t) {
  return pthread_join(t->th, NULL);
}
#endif

typedef struct mm_manifest {
  char *phi_path;
  char *qwen_path;
  char *deepseek_path;
  int synthesizer_index;
  float weights[3];
} mm_manifest;

typedef struct mm_sb {
  char *buf;
  size_t len;
  size_t cap;
} mm_sb;

static int mm_sb_grow(mm_sb *sb, size_t add);
static int mm_sb_append(mm_sb *sb, const char *s);
static int mm_sb_appendf(mm_sb *sb, const char *fmt, ...);

static char *mm_strdup(const char *s) {
  if (!s) return NULL;
  size_t n = strlen(s);
  char *out = (char *)malloc(n + 1);
  if (!out) return NULL;
  memcpy(out, s, n + 1);
  return out;
}

static int mm_json_write_escaped(FILE *f, const char *s) {
  if (!f) return -1;
  if (!s) s = "";
  for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
    unsigned char c = *p;
    switch (c) {
      case '\"':
        if (fputs("\\\"", f) < 0) return -1;
        break;
      case '\\':
        if (fputs("\\\\", f) < 0) return -1;
        break;
      case '\b':
        if (fputs("\\b", f) < 0) return -1;
        break;
      case '\f':
        if (fputs("\\f", f) < 0) return -1;
        break;
      case '\n':
        if (fputs("\\n", f) < 0) return -1;
        break;
      case '\r':
        if (fputs("\\r", f) < 0) return -1;
        break;
      case '\t':
        if (fputs("\\t", f) < 0) return -1;
        break;
      default:
        if (c < 0x20) {
          // Control characters -> \u00XX
          if (fprintf(f, "\\u%04x", (unsigned)c) < 0) return -1;
        } else {
          if (fputc((int)c, f) == EOF) return -1;
        }
        break;
    }
  }
  return 0;
}

static int mm_write_manifest_json(const char *path, const mm_manifest *m) {
  FILE *f = fopen(path, "wb");
  if (!f) return -1;
  int rc = 0;
  if (fputs("{\n  \"models\": {\n    \"phi\": \"", f) < 0) rc = -1;
  if (rc == 0 && mm_json_write_escaped(f, m->phi_path) != 0) rc = -1;
  if (rc == 0 && fputs("\",\n    \"qwen\": \"", f) < 0) rc = -1;
  if (rc == 0 && mm_json_write_escaped(f, m->qwen_path) != 0) rc = -1;
  if (rc == 0 && fputs("\",\n    \"deepseek\": \"", f) < 0) rc = -1;
  if (rc == 0 && mm_json_write_escaped(f, m->deepseek_path) != 0) rc = -1;
  if (rc == 0 && fprintf(f, "\"\n  },\n  \"synthesizer_index\": %d,\n  \"weights\": [%.6f, %.6f, %.6f]\n}\n",
                          m->synthesizer_index,
                          m->weights[0],
                          m->weights[1],
                          m->weights[2]) < 0) {
    rc = -1;
  }
  fclose(f);
  return rc;
}

static int mm_load_model_verify(const char *path) {
  if (!path || !*path) return -1;
  struct llama_model_params mp = llama_model_default_params();
  struct llama_model *model = llama_model_load_from_file(path, mp);
  if (!model) return -1;
  llama_model_free(model);
  return 0;
}

typedef struct mm_merge_thread_args {
  mm_manifest manifest;
  const char *out_path;
  int result;
  char err[256];
} mm_merge_thread_args;

static void mm_set_err(mm_merge_thread_args *a, const char *msg) {
  if (!a) return;
  snprintf(a->err, sizeof(a->err), "%s", msg ? msg : "unknown error");
}

static void *mm_merge_thread_main(void *vp) {
  mm_merge_thread_args *a = (mm_merge_thread_args *)vp;
  a->result = 1;

  llama_backend_init();

  if (mm_load_model_verify(a->manifest.phi_path) != 0) {
    mm_set_err(a, "failed to open phi model");
    goto done;
  }
  if (mm_load_model_verify(a->manifest.qwen_path) != 0) {
    mm_set_err(a, "failed to open qwen model");
    goto done;
  }
  if (mm_load_model_verify(a->manifest.deepseek_path) != 0) {
    mm_set_err(a, "failed to open deepseek model");
    goto done;
  }

  if (mm_write_manifest_json(a->out_path, &a->manifest) != 0) {
    mm_set_err(a, "failed to write manifest");
    goto done;
  }

  a->result = 0;
  mm_set_err(a, "ok");

done:
  llama_backend_free();
  return NULL;
}

int mm_merge(const mm_merge_opts *opts) {
  if (!opts || !opts->out_manifest_path || !opts->phi_path || !opts->qwen_path || !opts->deepseek_path) {
    return 2;
  }

  mm_merge_thread_args a;
  memset(&a, 0, sizeof(a));
  a.out_path = opts->out_manifest_path;
  a.manifest.phi_path = mm_strdup(opts->phi_path);
  a.manifest.qwen_path = mm_strdup(opts->qwen_path);
  a.manifest.deepseek_path = mm_strdup(opts->deepseek_path);
  a.manifest.synthesizer_index = (opts->synthesizer_index >= 0 && opts->synthesizer_index <= 2) ? opts->synthesizer_index : 1;
  a.manifest.weights[0] = opts->weights[0] == 0.0f ? 1.0f : opts->weights[0];
  a.manifest.weights[1] = opts->weights[1] == 0.0f ? 1.0f : opts->weights[1];
  a.manifest.weights[2] = opts->weights[2] == 0.0f ? 1.0f : opts->weights[2];

  if (!a.manifest.phi_path || !a.manifest.qwen_path || !a.manifest.deepseek_path) {
    free(a.manifest.phi_path);
    free(a.manifest.qwen_path);
    free(a.manifest.deepseek_path);
    return 3;
  }

  mm_thread th;
  memset(&th, 0, sizeof(th));
  if (mm_thread_create(&th, mm_merge_thread_main, &a) != 0) {
    free(a.manifest.phi_path);
    free(a.manifest.qwen_path);
    free(a.manifest.deepseek_path);
    return 4;
  }
  mm_thread_join(&th);

  free(a.manifest.phi_path);
  free(a.manifest.qwen_path);
  free(a.manifest.deepseek_path);
  return a.result;
}

// ---- Query path ----

static char *mm_read_all(const char *path, size_t *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return NULL;
  }
  long n = ftell(f);
  if (n < 0) {
    fclose(f);
    return NULL;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return NULL;
  }
  char *buf = (char *)malloc((size_t)n + 1);
  if (!buf) {
    fclose(f);
    return NULL;
  }
  size_t got = fread(buf, 1, (size_t)n, f);
  fclose(f);
  buf[got] = '\0';
  if (out_size) *out_size = got;
  return buf;
}

static const char *mm_skip_ws(const char *p) {
  while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++;
  return p;
}

static char *mm_parse_json_string_after_key(const char *json, const char *key) {
  // Extremely small parser: finds "key" then next ":" then quoted JSON string.
  // Designed for the exact manifest format we write.
  const char *p = strstr(json, key);
  if (!p) return NULL;
  p = strchr(p, ':');
  if (!p) return NULL;
  p++;
  p = mm_skip_ws(p);
  if (*p != '\"') return NULL;
  p++;
  mm_sb sb = {0};
  while (*p) {
    if (*p == '\"') {
      // end of string
      return sb.buf ? sb.buf : mm_strdup("");
    }
    if (*p == '\\') {
      p++;
      if (!*p) break;
      char outc = 0;
      switch (*p) {
        case '\"': outc = '\"'; break;
        case '\\': outc = '\\'; break;
        case '/': outc = '/'; break;
        case 'b': outc = '\b'; break;
        case 'f': outc = '\f'; break;
        case 'n': outc = '\n'; break;
        case 'r': outc = '\r'; break;
        case 't': outc = '\t'; break;
        // \uXXXX not supported (not needed for file paths)
        default: outc = *p; break;
      }
      char tmp[2] = {outc, 0};
      if (mm_sb_append(&sb, tmp) != 0) {
        free(sb.buf);
        return NULL;
      }
      p++;
      continue;
    }
    char tmp[2] = {*p, 0};
    if (mm_sb_append(&sb, tmp) != 0) {
      free(sb.buf);
      return NULL;
    }
    p++;
  }
  free(sb.buf);
  return NULL;
}

static int mm_parse_json_int_after_key(const char *json, const char *key, int *out) {
  const char *p = strstr(json, key);
  if (!p) return -1;
  p = strchr(p, ':');
  if (!p) return -1;
  p++;
  p = mm_skip_ws(p);
  char *end = NULL;
  long v = strtol(p, &end, 10);
  if (end == p) return -1;
  *out = (int)v;
  return 0;
}

static int mm_load_manifest(const char *manifest_path, mm_manifest *out) {
  memset(out, 0, sizeof(*out));
  size_t sz = 0;
  char *json = mm_read_all(manifest_path, &sz);
  if (!json) return -1;

  out->phi_path = mm_parse_json_string_after_key(json, "\"phi\"");
  out->qwen_path = mm_parse_json_string_after_key(json, "\"qwen\"");
  out->deepseek_path = mm_parse_json_string_after_key(json, "\"deepseek\"");
  if (!out->phi_path || !out->qwen_path || !out->deepseek_path) {
    free(out->phi_path);
    free(out->qwen_path);
    free(out->deepseek_path);
    free(json);
    return -1;
  }
  if (mm_parse_json_int_after_key(json, "\"synthesizer_index\"", &out->synthesizer_index) != 0) {
    out->synthesizer_index = 1;
  }
  // Weights are optional; defaults to 1.
  out->weights[0] = 1.0f;
  out->weights[1] = 1.0f;
  out->weights[2] = 1.0f;

  free(json);
  return 0;
}

static void mm_free_manifest(mm_manifest *m) {
  if (!m) return;
  free(m->phi_path);
  free(m->qwen_path);
  free(m->deepseek_path);
  memset(m, 0, sizeof(*m));
}

static int mm_sb_grow(mm_sb *sb, size_t add) {
  size_t need = sb->len + add + 1;
  if (need <= sb->cap) return 0;
  size_t ncap = sb->cap ? sb->cap : 1024;
  while (ncap < need) ncap *= 2;
  char *nb = (char *)realloc(sb->buf, ncap);
  if (!nb) return -1;
  sb->buf = nb;
  sb->cap = ncap;
  return 0;
}

static int mm_sb_append(mm_sb *sb, const char *s) {
  size_t n = s ? strlen(s) : 0;
  if (mm_sb_grow(sb, n) != 0) return -1;
  if (n) memcpy(sb->buf + sb->len, s, n);
  sb->len += n;
  sb->buf[sb->len] = 0;
  return 0;
}

static int mm_sb_appendf(mm_sb *sb, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  char tmp[4096];
  int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  if (n < 0) return -1;
  if ((size_t)n >= sizeof(tmp)) return -1;
  return mm_sb_append(sb, tmp);
}

static char *mm_generate_once(const char *model_path, const char *prompt, int max_tokens, float temperature) {
  struct llama_model_params mp = llama_model_default_params();
  struct llama_model *model = llama_model_load_from_file(model_path, mp);
  if (!model) return NULL;
  const struct llama_vocab *vocab = llama_model_get_vocab(model);

  struct llama_context_params cp = llama_context_default_params();
  cp.n_ctx = 4096;
  struct llama_context *ctx = llama_init_from_model(model, cp);
  if (!ctx) {
    llama_model_free(model);
    return NULL;
  }

  // Tokenize prompt.
  const int n_prompt = (int)strlen(prompt);
  int n_tok_cap = n_prompt + 32;
  llama_token *tokens = (llama_token *)malloc(sizeof(llama_token) * (size_t)n_tok_cap);
  if (!tokens) {
    llama_free(ctx);
    llama_model_free(model);
    return NULL;
  }

  int n_tokens = llama_tokenize(vocab, prompt, n_prompt, tokens, n_tok_cap, true, false);
  if (n_tokens < 0) {
    free(tokens);
    llama_free(ctx);
    llama_model_free(model);
    return NULL;
  }

  struct llama_batch batch = llama_batch_init(n_tokens, 0, 1);
  for (int i = 0; i < n_tokens; i++) {
    batch.token[i] = tokens[i];
    batch.pos[i] = i;
    batch.n_seq_id[i] = 1;
    batch.seq_id[i][0] = 0;
    batch.logits[i] = false;
  }
  batch.logits[n_tokens - 1] = true;
  batch.n_tokens = n_tokens;

  if (llama_decode(ctx, batch) != 0) {
    llama_batch_free(batch);
    free(tokens);
    llama_free(ctx);
    llama_model_free(model);
    return NULL;
  }

  mm_sb out = {0};
  int cur_pos = n_tokens;
  for (int i = 0; i < max_tokens; i++) {
    const float *logits = llama_get_logits(ctx);
    const int n_vocab = llama_vocab_n_tokens(vocab);
    // Very small sampler: temperature + greedy if temperature <= 0.
    int next = 0;
    float best = logits[0];
    if (temperature <= 0.0f) {
      for (int t = 1; t < n_vocab; t++) {
        if (logits[t] > best) {
          best = logits[t];
          next = t;
        }
      }
    } else {
      // Softmax sampling (O(n_vocab)); minimal implementation.
      double maxl = logits[0] / temperature;
      for (int t = 1; t < n_vocab; t++) {
        double v = logits[t] / temperature;
        if (v > maxl) maxl = v;
      }
      double sum = 0.0;
      // We do a two-pass with a small reservoir CDF selection.
      // Use rand() for minimal deps (caller can srand()).
      for (int t = 0; t < n_vocab; t++) {
        sum += exp((logits[t] / temperature) - maxl);
      }
      double r = ((double)rand() / (double)RAND_MAX) * sum;
      double c = 0.0;
      for (int t = 0; t < n_vocab; t++) {
        c += exp((logits[t] / temperature) - maxl);
        if (c >= r) {
          next = t;
          break;
        }
      }
    }

    if (next == llama_vocab_eos(vocab)) break;

    // Convert token -> text piece
    char piece[512];
    int n_piece = llama_token_to_piece(vocab, (llama_token)next, piece, (int)sizeof(piece), 0, false);
    if (n_piece > 0) {
      piece[n_piece] = 0;
      mm_sb_append(&out, piece);
    }

    // Feed token back
    struct llama_batch b2 = llama_batch_init(1, 0, 1);
    b2.token[0] = (llama_token)next;
    b2.pos[0] = cur_pos++;
    b2.n_seq_id[0] = 1;
    b2.seq_id[0][0] = 0;
    b2.logits[0] = true;
    b2.n_tokens = 1;
    if (llama_decode(ctx, b2) != 0) {
      llama_batch_free(b2);
      break;
    }
    llama_batch_free(b2);
  }

  llama_batch_free(batch);
  free(tokens);
  llama_free(ctx);
  llama_model_free(model);
  return out.buf ? out.buf : mm_strdup("");
}

static const char *mm_model_name_for_index(int idx) {
  switch (idx) {
    case 0: return "Phi-3-mini";
    case 1: return "Qwen3-0.6B";
    case 2: return "DeepSeek-R1-Distill-Qwen-1.5B";
    default: return "unknown";
  }
}

char *mm_query(const char *manifest_path, const char *prompt, const mm_query_opts *opts) {
  if (!manifest_path || !prompt) return NULL;

  mm_manifest m;
  if (mm_load_manifest(manifest_path, &m) != 0) return NULL;

  const int max_per = (opts && opts->max_tokens_per_model > 0) ? opts->max_tokens_per_model : 256;
  const int max_syn = (opts && opts->max_tokens_synthesis > 0) ? opts->max_tokens_synthesis : 256;
  const float temp = (opts) ? opts->temperature : 0.7f;
  int synth = m.synthesizer_index;
  if (opts && opts->synthesizer_index_override >= 0 && opts->synthesizer_index_override <= 2) {
    synth = opts->synthesizer_index_override;
  }

  const char *paths[3] = {m.phi_path, m.qwen_path, m.deepseek_path};

  llama_backend_init();

  // Generate individual answers (separately, so tokenizer differences don't matter).
  char *answers[3] = {0};
  for (int i = 0; i < 3; i++) {
    answers[i] = mm_generate_once(paths[i], prompt, max_per, temp);
    if (!answers[i]) answers[i] = mm_strdup("");
  }

  // Build synthesis prompt and ask synthesizer to produce final response.
  mm_sb syn = {0};
  mm_sb_append(&syn,
               "You are an answer synthesizer. Combine the three model answers into one high-quality final answer.\n"
               "Rules:\n"
               "- Be concise.\n"
               "- If answers disagree, explain the most likely correct choice.\n"
               "- Do not mention you are synthesizing.\n"
               "\n"
               "USER PROMPT:\n");
  mm_sb_append(&syn, prompt);
  mm_sb_append(&syn, "\n\nMODEL ANSWERS:\n");
  for (int i = 0; i < 3; i++) {
    mm_sb_appendf(&syn, "\n[%s]\n%s\n", mm_model_name_for_index(i), answers[i] ? answers[i] : "");
  }
  mm_sb_append(&syn, "\nFINAL ANSWER:\n");

  char *final = mm_generate_once(paths[synth], syn.buf ? syn.buf : "", max_syn, temp);

  for (int i = 0; i < 3; i++) free(answers[i]);
  free(syn.buf);

  llama_backend_free();
  mm_free_manifest(&m);
  return final;
}

