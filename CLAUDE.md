# Project conventions

## C++ (`app/src/main/cpp`)

- Write C++, not C. Use `std::array` instead of C arrays, `std::span` and `std::string_view` for
  views, and plain assignment instead of `memcpy`/`strcpy`. Keep C-style code only at the boundary
  with a C API (OpenXR, EGL, JNI) or a raw byte buffer, and convert there (`.data()`, `CopyName`).
- Prefer the `class` keyword over `struct`, plain data included: `class Plane { public: ... };`.
  `struct` stays only where another language needs it (the WGSL side of `shader_types.h`).
- Never leave a member uninitialized: give every member a default initializer (`{}`, `= 0`,
  `= nullptr`, `= Mat4::Identity()`...).
- Owned C handles go in the `<Object>Ptr` aliases of `handle_ptr.h`, never a bare `std::unique_ptr`.
- Structs shared with WGSL shaders are declared once, in `shader_types.h`.
