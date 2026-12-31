#pragma once

#include <string>
#include <vector>

namespace pysafe {

struct VenvOptions {
    bool system_site_packages = false;
    bool clear = false;
    std::string prompt;
};

// Native C++23 virtual environment creator (zero libpython)
void create_venv(const std::string& target_dir,
                 const std::string& pysafe_executable,
                 const VenvOptions& opts = {});

// Detects active venv root (from executable path or $VIRTUAL_ENV), or empty string if none
std::string detect_active_venv(const std::string& exe_path = "");

// Checks whether pyvenv.cfg has `include-system-site-packages = true`
bool venv_includes_system_site(const std::string& venv_root);

// Returns the target site-packages directory for pip installs
std::string resolve_pip_site_packages(const std::string& exe_path = "", const std::string& explicit_target = "");

// Native C++23 CLI entry points for `pysafe -m venv ...` and `pysafe -m pip ...`
int run_venv_cli(const std::vector<std::string>& args, const std::string& pysafe_exe);
int run_pip_cli(const std::vector<std::string>& args, const std::string& pysafe_exe);

// Memory-safe pure C++23 ZIP/wheel (.whl) extractor (using zlib, with Zip-Slip protection)
std::vector<std::string> extract_wheel_zip(const std::string& wheel_bytes, const std::string& dest_dir);

} // namespace pysafe
