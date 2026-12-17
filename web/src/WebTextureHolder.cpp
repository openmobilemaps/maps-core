#include "ImageValTextureHolder.h"
#include "NativeTextureHolderInterface.h"

#include <emscripten.h>
#include <emscripten/bind.h>

/**
 * Create TextureHolderInterface from a "DOM pixel source", which can be one of:
 *
 *   - ImageBitmap
 *   - ImageData
 *   - HTMLImageElement
 *   - HTMLCanvasElement
 *   - HTMLVideoElement
 *   - OffscreenCanvas
 *   - VideoFrame
 *
 * The width/height of the texture are determined by the `width`/`height`
 * instance properties of `img`.
 */
emscripten::val createTextureHolder(emscripten::val img) {
    auto textureHolder = ImageValTextureHolder::create(img);
    return djinni_generated::NativeTextureHolderInterface::fromCpp(textureHolder);
}

EMSCRIPTEN_BINDINGS(_web_texture_holder) {
    emscripten::function("createTextureHolder", &createTextureHolder);
}
