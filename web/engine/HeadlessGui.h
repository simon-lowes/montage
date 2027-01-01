// Ensures a headless QGuiApplication with FreeType + embedded Liberation Sans font is running
// in WebAssembly Workers and Node without touching window/document or DOM APIs.
#pragma once

namespace montage::web {

void ensureHeadlessGui();

}  // namespace montage::web
