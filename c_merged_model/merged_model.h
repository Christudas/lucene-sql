// Minimal "merged model" wrapper around multiple GGUF models.
// This does NOT weight-merge tensors. Instead it creates an ensemble manifest
// and queries the component models, then synthesizes a single final answer.
//
// Requires llama.cpp (llama.h + libllama) and native threads:
// - Windows: CreateThread
// - POSIX: pthread
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mm_merge_opts {
  // Where to write the merged manifest (JSON).
  const char *out_manifest_path;

  // Paths to the GGUF models.
  const char *phi_path;
  const char *qwen_path;
  const char *deepseek_path;

  // Which model should be used as the "synthesizer" to combine the
  // individual model answers into one final answer.
  // 0 = Phi, 1 = Qwen3, 2 = DeepSeek (default: 1)
  int synthesizer_index;

  // Optional user-defined weights for ranking / synthesis prompt metadata.
  // These weights do not perform tensor merging.
  float weights[3];
} mm_merge_opts;

typedef struct mm_query_opts {
  // Max tokens each component model should generate for its own answer.
  int max_tokens_per_model;

  // Max tokens the synthesizer model should generate for the final answer.
  int max_tokens_synthesis;

  // Sampling temperature (used for all generations).
  float temperature;

  // Optional: override which model is used as synthesizer (same meaning as above).
  // If negative, uses the value from the manifest.
  int synthesizer_index_override;
} mm_query_opts;

// Creates the merged manifest (JSON) after verifying the models can be opened.
// A background thread is used to load the models and write the manifest.
// Returns 0 on success, non-zero on failure.
int mm_merge(const mm_merge_opts *opts);

// Queries the merged model described by `manifest_path`.
// Returns a newly-allocated UTF-8 string containing the final answer.
// Caller must free() the returned pointer. Returns NULL on failure.
char *mm_query(const char *manifest_path, const char *prompt, const mm_query_opts *opts);

#ifdef __cplusplus
}
#endif

