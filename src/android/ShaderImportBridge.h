#pragma once
#include <string>
#include <memory>
#include <vector>
#include "engine/shaderpack/ZipPack.h"
namespace modmenu::android::shaderimport {
// Bridges the launcher's EXISTING Android ACTION_OPEN_DOCUMENT flow to OptLevi.
// The launcher supplies a temporary app-private file and deletes it immediately
// after the callback; the callback must copy the file before returning.
struct Result { bool success = false; std::string message; };
bool install();
void uninstall();
bool openPicker();
bool consumeResult(Result& result);
bool available();
void scanLocal();
std::vector<std::filesystem::path> localFiles();
std::string localDirectory();
bool importLocal(std::filesystem::path const& path);
bool busy();
// Deletes only a catalogued imported ZIP, never the original Downloads file.
bool deletePack(std::shared_ptr<const optlevi::engine::shaderpack::Pack> const& pack, std::string& error);
bool pickerOpen();
bool takeReturnRequest();
std::vector<std::shared_ptr<const optlevi::engine::shaderpack::Pack>> packs();
} // namespace modmenu::android::shaderimport
