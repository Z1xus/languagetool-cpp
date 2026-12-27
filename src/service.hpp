#pragma once

#include <filesystem>

void run_daemon(const std::filesystem::path& data);
void fix_selection();
int correct_input();
int check_input();
