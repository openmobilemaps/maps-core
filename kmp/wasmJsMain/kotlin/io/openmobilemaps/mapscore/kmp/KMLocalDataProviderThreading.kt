@file:OptIn(kotlin.js.ExperimentalWasmJsInterop::class)
package io.openmobilemaps.mapscore.kmp

actual fun KMTiled2dMapVectorLayerLocalDataProviderInterface.forMapThreads(
    scheduler: KMSchedulerInterface,
): KMTiled2dMapVectorLayerLocalDataProviderInterface = KMTiled2dMapVectorLayerLocalDataProviderInterfaceFromJs(
    KMDjinniWasm.call(
        KMDjinniWasm.get(KMDjinniWasm.requireModule(), "WebLocalDataProvider"),
        "asLocalDataProviderInterface",
        KMTiled2dMapVectorLayerLocalDataProviderInterfaceToJs(this),
        KMSchedulerInterfaceToJs(scheduler),
    )
)
