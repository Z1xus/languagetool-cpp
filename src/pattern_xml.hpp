#pragma once

#include <filesystem>
#include <memory>
#include <pugixml.hpp>

std::unique_ptr<pugi::xml_document> load_xml_with_entities(const std::filesystem::path& path);
