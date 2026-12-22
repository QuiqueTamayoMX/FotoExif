#pragma once

#include <string>

bool is_shell_integrated();
bool install_shell_integration(std::string& error_msg);
bool remove_shell_integration(std::string& error_msg);
