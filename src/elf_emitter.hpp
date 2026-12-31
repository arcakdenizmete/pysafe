#pragma once

#include "ast.hpp"
#include "bytecode.hpp"
#include "value.hpp"

#include <string>
#include <vector>

namespace pysafe {

// Compiles a Python module + its bytecode into a standalone native Linux ELF executable.
// Pure numeric functions are AOT-compiled to native C++23 x86_64 code; all dynamic Python,
// stdlib, and pip package imports run on the embedded libpysafe_core runtime (zero libpython).
void emit_elf_executable(const std::string& source_path,
                         const std::vector<StmtPtr>& ast,
                         const Chunk& chunk,
                         const Heap& heap,
                         const std::string& output_elf_path);

} // namespace pysafe
