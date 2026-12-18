package io.openmobilemaps.mapscore.kmp

import swiftPMImport.io.openmobilemaps.mapscore.kmp.MCTextureLoader

class KMBasicLoader constructor() : KMLoaderInterface {
    private val delegate = MCTextureLoader()

    override fun loadTexture(url: String, etag: String?, generateMipmaps: Boolean, premultiplyAlpha: Boolean): KMTextureLoaderResult =
        delegate.loadTexture(url, etag, generateMipmaps, premultiplyAlpha).asKmp()

    override fun loadData(url: String, etag: String?): KMDataLoaderResult =
        delegate.loadData(url, etag).asKmp()

    override fun loadTextureAsync(url: String, etag: String?, generateMipmaps: Boolean, premultiplyAlpha: Boolean): KMFuture<KMTextureLoaderResult> =
        delegate.loadTextureAsync(url, etag, generateMipmaps, premultiplyAlpha).asKmp()

    override fun loadDataAsync(url: String, etag: String?): KMFuture<KMDataLoaderResult> =
        delegate.loadDataAsync(url, etag).asKmp()

    override fun hasCached(url: String): Boolean? =
        delegate.hasCached(url)?.let { it as Int != 0 }

    override fun cancel(url: String) {
        delegate.cancel(url)
    }
}
