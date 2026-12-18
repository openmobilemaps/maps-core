package io.openmobilemaps.mapscore.kmp

import platform.Foundation.NSData
import swiftPMImport.io.openmobilemaps.mapscore.kmp.MCTextureHolderInterfaceProtocol
import swiftPMImport.io.openmobilemaps.mapscore.kmp.TextureHolder

public fun createTextureHolder(data: KMDataRef, generateMipmaps: Boolean = false, premultiplyAlpha: Boolean = true): KMTextureHolderInterface? =
    (TextureHolder(data = data.asPlatform(), generateMipmaps = generateMipmaps, premultiplyAlpha = premultiplyAlpha) as? MCTextureHolderInterfaceProtocol)?.asKmp()

public fun createPremultipliedTextureHolder(data: KMDataRef): KMTextureHolderInterface? =
    (TextureHolder(premultipliedData = data.asPlatform()) as? MCTextureHolderInterfaceProtocol)?.asKmp()

public fun createTextureHolder(bitmapData: NSData, width: Long, height: Long, generateMipmaps: Boolean = false): KMTextureHolderInterface? =
    (TextureHolder(bitmapData = bitmapData, width = width, height = height, generateMipmaps = generateMipmaps) as? MCTextureHolderInterfaceProtocol)?.asKmp()
