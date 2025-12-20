#include "merged_model.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void trim_newline(char *s) {
  if (!s) return;
  size_t n = strlen(s);
  while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) {
    s[n - 1] = 0;
    n--;
  }
}

static int prompt_line(const char *label, char *buf, size_t cap, const char *def) {
  if (!buf || cap == 0) return -1;
  if (def && *def) {
    printf("%s [%s]: ", label, def);
  } else {
    printf("%s: ", label);
  }
  if (!fgets(buf, (int)cap, stdin)) return -1;
  trim_newline(buf);
  if (buf[0] == 0 && def) {
    strncpy(buf, def, cap - 1);
    buf[cap - 1] = 0;
  }
  return 0;
}

int main(void) {
  srand((unsigned)time(NULL));

  printf("Merged GGUF ensemble CLI\n");
  printf("1) Merge (build merged manifest)\n");
  printf("2) Query (ask merged model)\n");
  printf("Choose [1/2]: ");

  char choice[16] = {0};
  if (!fgets(choice, (int)sizeof(choice), stdin)) return 1;

  if (choice[0] == '1') {
    char phi[1024], qwen[1024], deepseek[1024], outm[1024], synth[32];
    if (prompt_line("Path to Phi-3-mini-4k-instruct-q4.gguf", phi, sizeof(phi), "Phi-3-mini-4k-instruct-q4.gguf") != 0) return 1;
    if (prompt_line("Path to Qwen3-0.6B-Q4_K_M.gguf", qwen, sizeof(qwen), "Qwen3-0.6B-Q4_K_M.gguf") != 0) return 1;
    if (prompt_line("Path to DeepSeek-R1-Distill-Qwen-1.5B-Q4_K_M.gguf", deepseek, sizeof(deepseek),
                    "DeepSeek-R1-Distill-Qwen-1.5B-Q4_K_M.gguf") != 0)
      return 1;
    if (prompt_line("Output manifest path", outm, sizeof(outm), "merged_model.json") != 0) return 1;
    if (prompt_line("Synthesizer index (0=Phi,1=Qwen,2=DeepSeek)", synth, sizeof(synth), "1") != 0) return 1;

    mm_merge_opts mo;
    memset(&mo, 0, sizeof(mo));
    mo.out_manifest_path = outm;
    mo.phi_path = phi;
    mo.qwen_path = qwen;
    mo.deepseek_path = deepseek;
    mo.synthesizer_index = atoi(synth);
    mo.weights[0] = 1.0f;
    mo.weights[1] = 1.0f;
    mo.weights[2] = 1.0f;

    int rc = mm_merge(&mo);
    if (rc == 0) {
      printf("Merge complete. Wrote manifest: %s\n", outm);
      return 0;
    }
    printf("Merge failed (code %d)\n", rc);
    return 2;
  }

  if (choice[0] == '2') {
    char manifest[1024], prompt[4096];
    if (prompt_line("Manifest path", manifest, sizeof(manifest), "merged_model.json") != 0) return 1;
    if (prompt_line("Prompt", prompt, sizeof(prompt), NULL) != 0) return 1;

    mm_query_opts qo;
    memset(&qo, 0, sizeof(qo));
    qo.max_tokens_per_model = 256;
    qo.max_tokens_synthesis = 256;
    qo.temperature = 0.7f;
    qo.synthesizer_index_override = -1;

    char *ans = mm_query(manifest, prompt, &qo);
    if (!ans) {
      printf("Query failed.\n");
      return 3;
    }
    printf("\n--- Answer ---\n%s\n", ans);
    free(ans);
    return 0;
  }

  printf("Unknown choice.\n");
  return 1;
}

