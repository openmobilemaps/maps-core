package io.openmobilemaps.mapscore.kmp

import java.nio.ByteBuffer

internal actual fun decodeTextureHolder(imageBytes: ByteArray, generateMipmaps: Boolean, premultiplyAlpha: Boolean): KMTextureHolderInterface? {
	val buffer = ByteBuffer.allocateDirect(imageBytes.size)
	buffer.put(imageBytes)
	buffer.rewind()
	return createTextureHolder(buffer, premultiplyAlpha = premultiplyAlpha)
}
