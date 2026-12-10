# Coq interactive proof: UTF-8 decoder correctness

`Utf8Decoder.v` contains a machine-checked proof, with zero axioms and
zero admits (`Print Assumptions` reports "Closed under the global context"
for both theorems), of the two central correctness properties of the
terminal's UTF-8 decoder model, against an *independently written*
inductive specification of RFC 3629:

- **completeness**: every byte sequence satisfying the independent
  `valid_encoding` spec decodes to the specified scalar value.
- **soundness**: every byte sequence the decoder accepts satisfies the
  independent spec — nothing malformed is ever accepted.

The spec is independent in that it was written directly from RFC 3629
Table 3-1 (shortest-form constraints on decoded values, surrogate
exclusion, range limits) rather than derived from the implementation;
the proof therefore cross-validates implementation intent against the
standard rather than against itself. Two genuine spec-level errors
(shortest-form constraints mis-stated on payload bits instead of decoded
values) were found and corrected during the proof work itself.

Layered with the CBMC harnesses, which verify the actual C implementation
bit-exactly (including bitwise/arithmetic correspondence and exhaustive
rejection of all malformed sequence classes), the two machine proof
systems compose without gaps: CBMC covers the C level, Coq covers the
specification level.

Build check: `coqc Utf8Decoder.v` (Coq 8.15).
