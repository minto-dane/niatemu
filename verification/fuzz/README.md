# coverage-guided fuzzing

build:
    clang -O1 -g -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all \
        -o lfuzz verification/fuzz/fuzz_libfuzzer.c src/core/*.c \
        -I src -lutf8proc -lm

run (long campaign, parallel workers):
    ./lfuzz verification/fuzz/seed_corpus -artifact_prefix=artifacts/ \
        -max_len=2048 -timeout=10 -rss_limit_mb=2048 -jobs=4 -workers=4

oracles in the target:
  1. ASan/UBSan memory safety over the whole core
  2. term_validate_invariants after every write/resize
  3. chunk determinism: bulk vs irregularly chunked writes must produce
     identical final state (hash-compared)
  4. interleaved resizes driven by input bytes
