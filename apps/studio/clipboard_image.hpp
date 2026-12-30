#pragma once
#include <filesystem>
#include <memory>
#include <string>

namespace maha::studio {
struct ClipboardImage {
    std::filesystem::path file;
    unsigned width{}, height{};
    ~ClipboardImage();
};
using Attachment = std::shared_ptr<const ClipboardImage>;
Attachment clipboard_image();
Attachment png_image(void* data);
Attachment bitmap_image(void* bitmap);

struct PromptPaste {
    Attachment (*read)() = clipboard_image;
    Attachment image;
    std::string error;
    void input(std::string& prompt, float height);
};
}
