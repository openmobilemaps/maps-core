package io.openmobilemaps.mapscore.kmp

actual object KMMapInterfaceBridge {
    actual fun wrap(nativeHandle: Any): KMMapInterface = KMMapInterface(nativeHandle)
}

/** Call with the resources returned by the web MapController.initialize(). */
fun wrapWebMap(resources: dynamic): KMMapInterface {
    KMDjinniJs.initialize(resources.mapsdk)
    return KMMapInterfaceBridge.wrap(resources.map as Any)
}
