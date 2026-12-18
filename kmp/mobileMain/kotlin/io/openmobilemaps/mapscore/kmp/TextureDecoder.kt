package io.openmobilemaps.mapscore.kmp

internal expect fun decodeTextureHolder(
	imageBytes: ByteArray,
	generateMipmaps: Boolean = false,
	premultiplyAlpha: Boolean = true,
): KMTextureHolderInterface?