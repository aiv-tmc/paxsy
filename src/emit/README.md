# Code generation (`src/emit/`)

Contains code emitters and backend-specific lowering. The native emitter is the primary x86-64 path; alternate emitters may have different feature coverage. A construct accepted by the parser or HIR is not automatically supported by every backend.
