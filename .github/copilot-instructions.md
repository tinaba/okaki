# Development Guidelines (C++ / Rust)

## Mandatory Rules to Prevent Compilation Errors
1. **Never Guess APIs or Signatures**: Before using external crates/libraries or existing structs, classes, and functions, always read the relevant source files, headers, `Cargo.toml`, or `CMakeLists.txt` to verify exact definitions and versions.
2. **Strict Ownership & Type Safety (Rust)**:
   - Avoid unnecessary `.clone()` or `.unwrap()` calls; strictly adhere to borrowing rules (lifetimes) and handle `Result` / `Option` properly.
   - When dealing with complex trait bounds or generics, verify the exact type signatures before writing the implementation.
3. **Header Hygiene & Memory Safety (C++)**:
   - Double-check all required `#include` directives for both standard library headers and internal project headers.
   - Avoid raw pointer ownership; strictly follow RAII principles using smart pointers (`std::unique_ptr`, `std::shared_ptr`) and standard containers.

## Post-Implementation Self-Verification (Mandatory in Agent Mode)
After modifying any code, you **must** run the build/check command via the terminal tool and resolve all errors before reporting completion:
- **For Rust**: Run `cargo check --all-targets` (and `cargo clippy` or `cargo test` when applicable).
- **For C++**: Run the project build command (e.g., `cmake --build build`).

If a compilation error occurs, carefully read the line numbers and compiler diagnostics and fix the root cause rather than applying superficial casts or suppressions.

---

## Project-Specific Rules & Lessons Learned (Living Section)
<!-- Update this section incrementally as the project grows and new error patterns are discovered. -->
- **Environment & Build**: [TODO: Add C++ standard, compiler, Rust edition, or custom build flags once established]
- **Architecture & Conventions**: [TODO: Add project-specific naming, module layout, or error-handling conventions]
- **Known Pitfalls (Do Not Repeat)**:
  - *(Add recurring compiler errors, crate API quirks, or header issues here)*
