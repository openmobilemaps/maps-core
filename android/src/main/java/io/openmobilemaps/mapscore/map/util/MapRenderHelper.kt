package io.openmobilemaps.mapscore.map.util

import android.graphics.Bitmap
import io.openmobilemaps.mapscore.shared.graphics.common.Vec2I
import io.openmobilemaps.mapscore.shared.map.LayerReadyState
import io.openmobilemaps.mapscore.shared.map.MapConfig
import io.openmobilemaps.mapscore.shared.map.MapReadyCallbackInterface
import io.openmobilemaps.mapscore.shared.map.coordinates.RectCoord
import io.openmobilemaps.mapscore.shared.map.scheduling.ExecutionEnvironment
import io.openmobilemaps.mapscore.shared.map.scheduling.TaskConfig
import io.openmobilemaps.mapscore.shared.map.scheduling.TaskInterface
import io.openmobilemaps.mapscore.shared.map.scheduling.TaskPriority
import kotlinx.coroutines.*
import java.util.concurrent.TimeUnit
import kotlin.coroutines.EmptyCoroutineContext
import kotlin.time.Duration.Companion.milliseconds

open class MapRenderHelper {

	companion object {
		@JvmStatic
		fun renderMap(
			coroutineScope: CoroutineScope,
			mapConfig: MapConfig,
			onSetupMap: (MapViewInterface) -> Unit,
			onStateUpdate: (MapViewRenderState) -> Unit,
			renderBounds: RectCoord,
			renderBoundsPaddingPc: Float = 0f,
			renderSizePx: Vec2I,
			renderDensity: Float = 72f,
			renderTimeoutSeconds: Float = 20f,
			destroyAfterRenderAction: Boolean = true,
			useMSAA: Boolean = false,
			is3D: Boolean = false,
		): OffscreenMapRenderer {
			onStateUpdate.invoke(MapViewRenderState.Loading)

			val mapRenderer = OffscreenMapRenderer(renderSizePx, renderDensity)
			mapRenderer.setupMap(coroutineScope, mapConfig, useMSAA, is3D)
			onSetupMap(mapRenderer)

			mapRenderer.requireMapInterface().getScheduler().addTask(object : TaskInterface() {
				override fun getConfig() = TaskConfig("render_task_start", 0, TaskPriority.NORMAL, ExecutionEnvironment.GRAPHICS)

				override fun run() {
					coroutineScope.launch(Dispatchers.Default) {
						render(mapRenderer, renderBounds, renderTimeoutSeconds, onStateUpdate, destroyAfterRenderAction, renderBoundsPaddingPc)
					}
				}
			})

			return mapRenderer
		}

		@JvmStatic
		fun reRenderMap(
			coroutineScope: CoroutineScope,
			mapRenderer: OffscreenMapRenderer,
			renderBounds: RectCoord,
			renderBoundsPaddingPc: Float = 0f,
			onStateUpdate: (MapViewRenderState) -> Unit,
			renderTimeoutSeconds: Float = 20f,
			destroyAfterRenderAction: Boolean = true,
		) {
			mapRenderer.requireMapInterface().getScheduler().addTask(object : TaskInterface() {
				override fun getConfig() = TaskConfig("render_task_start", 0, TaskPriority.NORMAL, ExecutionEnvironment.GRAPHICS)

				override fun run() {
					coroutineScope.launch(Dispatchers.Default) {
						render(mapRenderer, renderBounds, renderTimeoutSeconds, onStateUpdate, destroyAfterRenderAction, renderBoundsPaddingPc)
					}
				}
			})
		}

		@JvmStatic
		protected suspend fun render(
			mapRenderer: OffscreenMapRenderer,
			renderBounds: RectCoord,
			timeoutSeconds: Float,
			onStateUpdate: (MapViewRenderState) -> Unit,
			destroyAfterRenderAction: Boolean,
			boundsPaddingPc: Float,
		) {
			val job = currentCoroutineContext()[Job]
			val start = System.nanoTime()
			val timeoutMillis = (timeoutSeconds * 1000).toLong()
			var result: MapViewRenderState? = null
			var reportedLoading = false
			try {
				mapRenderer.requireMapInterface().drawReadyFrame(renderBounds, boundsPaddingPc, timeoutSeconds, object : MapReadyCallbackInterface() {
					override fun stateDidUpdate(state: LayerReadyState) {
						if (result != null || job?.isActive == false) return

						when (state) {
							LayerReadyState.NOT_READY -> {
								if (!reportedLoading) {
									reportedLoading = true
									onStateUpdate(MapViewRenderState.Loading)
								}
							}
							LayerReadyState.READY -> {
								val bitmapResult = CompletableDeferred<MapViewRenderState>()
								val callback = object : SaveFrameCallback {
									override fun onResultBitmap(bitmap: Bitmap) {
										bitmapResult.complete(MapViewRenderState.Finished(bitmap))
									}

									override fun onError() {
										bitmapResult.complete(MapViewRenderState.Error)
									}
								}
								result = try {
									// drawReadyFrame keeps the camera frozen until this callback returns.
									runBlocking(job ?: EmptyCoroutineContext) {
										val remainingMillis = timeoutMillis - TimeUnit.NANOSECONDS.toMillis(System.nanoTime() - start)
										withTimeoutOrNull(remainingMillis.milliseconds) {
											mapRenderer.saveFrame(
												SaveFrameSpec(
													outputFormat = SaveFrameSpec.OutputFormat.BITMAP,
													pixelFormat = SaveFrameSpec.PixelFormat.ARGB_8888
												),
												callback
											)
											bitmapResult.await()
										} ?: MapViewRenderState.Timeout
									}
								} catch (_: CancellationException) {
									MapViewRenderState.Error
								} catch (_: InterruptedException) {
									MapViewRenderState.Error
								} finally {
									mapRenderer.cancelSaveFrame(callback)
									bitmapResult.cancel()
								}
							}
							LayerReadyState.ERROR -> result = MapViewRenderState.Error
							LayerReadyState.TIMEOUT_ERROR -> result = MapViewRenderState.Timeout
						}
					}
				})
				onStateUpdate(if (job?.isActive == false) MapViewRenderState.Error else result ?: MapViewRenderState.Error)
			} finally {
				if (destroyAfterRenderAction) {
					mapRenderer.destroy()
				}
			}
		}
	}
}
