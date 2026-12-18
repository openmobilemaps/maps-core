package io.openmobilemaps.mapscore.map.util

import android.opengl.GLSurfaceView
import io.openmobilemaps.mapscore.graphics.GLThread
import io.openmobilemaps.mapscore.map.scheduling.AndroidSchedulerCallback
import io.openmobilemaps.mapscore.shared.graphics.common.Color
import io.openmobilemaps.mapscore.shared.graphics.common.Vec2I
import io.openmobilemaps.mapscore.shared.map.*
import io.openmobilemaps.mapscore.shared.map.coordinates.CoordinateConversionHelperInterface
import io.openmobilemaps.mapscore.shared.map.scheduling.TaskInterface
import io.openmobilemaps.mapscore.shared.map.scheduling.ThreadPoolScheduler
import kotlinx.coroutines.CoroutineScope
import java.util.concurrent.atomic.AtomicReference
import javax.microedition.khronos.egl.EGLConfig
import javax.microedition.khronos.opengles.GL10


open class OffscreenMapRenderer(val sizePx: Vec2I, val density: Float = 72f) : GLSurfaceView.Renderer, AndroidSchedulerCallback,
	MapViewInterface {

	private var glThread: GLThread? = null

	var mapInterface: MapInterface? = null
		private set

	private class FrameCapture(val spec: SaveFrameSpec, val callback: SaveFrameCallback) {
		var framesRemaining = spec.frameCountdown
	}

	private val pendingCapture = AtomicReference<FrameCapture?>()

	open fun setupMap(coroutineScope: CoroutineScope, mapConfig: MapConfig, useMSAA: Boolean = false, is3D: Boolean = false) {
		val scheduler = ThreadPoolScheduler.create()
		val mapInterface = MapInterface.createWithOpenGl(
			mapConfig,
			scheduler,
			density,
			is3D,
		)
		mapInterface.setCallbackHandler(object : MapCallbackInterface() {
			override fun invalidate() {
				glThread?.requestRender()
			}

			override fun onMapResumed() {
				// not used
			}
		})
		mapInterface.setBackgroundColor(Color(1f, 1f, 1f, 1f))
		this.mapInterface = mapInterface

		glThread = GLThread(
			onResumeCallback = this::onGlThreadResume,
			onPauseCallback = this::onGlThreadPause,
			onFinishingCallback = this::onGlThreadFinishing,
			usePbufferSurface = true
		).apply {
			this.useMSAA = useMSAA
			this.enforcedFinishInterval = 3
			onWindowResize(sizePx.x, sizePx.y)
			renderer = this@OffscreenMapRenderer
			doResume()
			start()
		}
	}

	protected open fun onGlThreadFinishing() {
		glThread?.renderer = null
		mapInterface?.destroy()
		mapInterface = null
	}

	protected open fun onGlThreadPause() {
		requireMapInterface().pause()
		requireMapInterface().getRenderingContext().asOpenGlRenderingContext()?.pause()
	}

	protected open fun onGlThreadResume() {
		requireMapInterface().getRenderingContext().asOpenGlRenderingContext()?.resume()
		requireMapInterface().resume()
	}

	fun setOnDrawCallback(onDrawCallback: (() -> Unit)? = null) {
		glThread?.onDrawCallback = onDrawCallback
	}

	override fun onSurfaceCreated(gl: GL10?, config: EGLConfig?) {
		requireMapInterface().getRenderingContext().onSurfaceCreated()
	}

	override fun onSurfaceChanged(gl: GL10?, width: Int, height: Int) {
		requireMapInterface().setViewportSize(Vec2I(width, height))
	}

	override fun onDrawFrame(gl: GL10?) {
		val capture = pendingCapture.get()
		val saveNextFrame = capture != null && --capture.framesRemaining < 0
		mapInterface?.apply {
			prepare()

			getRenderingContext().let { context ->
				context.getOffscreenRenderTargets().forEach { renderTarget ->
					if (!renderTarget.needsRender()) return@forEach
					val openGlRenderTarget = renderTarget.asGlRenderTargetInterface() ?: return@forEach
					// Allocation failure leaves the target dirty for the next requested frame.
					if (renderTarget.getTexture(context.getViewportSize()) == null) return@forEach
					openGlRenderTarget.bindFramebuffer(context)
					drawOffscreenFrame(renderTarget)
					renderTarget.didRender()
					openGlRenderTarget.unbindFramebuffer()
				}
			}

			compute()
			drawFrame()
		}
		if (capture != null) {
			if (saveNextFrame) {
				if (pendingCapture.compareAndSet(capture, null)) {
					SaveFrameUtil.saveCurrentFrame(sizePx, capture.spec, capture.callback)
				}
			} else if (pendingCapture.get() === capture) {
				glThread?.requestRender()
			}
		}
	}

	override fun scheduleOnGlThread(task: TaskInterface) {
		glThread?.queueEvent { task.run() }
	}

	fun resume() {
		glThread?.doResume()
	}

	fun destroy() {
		pendingCapture.set(null)
		mapInterface?.setCallbackHandler(null)
		val glThread = glThread
		this.glThread = null
		glThread?.apply {
			doPause()
			finish()
		}
	}

	override fun setBackgroundColor(color: Color) {
		requireMapInterface().setBackgroundColor(color)
	}

	override fun addLayer(layer: LayerInterface) {
		requireMapInterface().addLayer(layer)
	}

	override fun insertLayerAt(layer: LayerInterface, at: Int) {
		requireMapInterface().insertLayerAt(layer, at)
	}

	override fun insertLayerAbove(layer: LayerInterface, above: LayerInterface) {
		requireMapInterface().insertLayerAbove(layer, above)
	}

	override fun insertLayerBelow(layer: LayerInterface, below: LayerInterface) {
		requireMapInterface().insertLayerBelow(layer, below)
	}

	override fun removeLayer(layer: LayerInterface) {
		requireMapInterface().removeLayer(layer)
	}

	override fun getCamera(): MapCameraInterface {
		return requireMapInterface().getCamera()
	}

	override fun getCoordinateConversionHelper(): CoordinateConversionHelperInterface {
		return requireMapInterface().getCoordinateConverterHelper()
	}

	fun saveFrame(saveFrameSpec: SaveFrameSpec, saveFrameCallback: SaveFrameCallback) {
		pendingCapture.set(FrameCapture(saveFrameSpec, saveFrameCallback))
		glThread?.requestRender()
	}

	internal fun cancelSaveFrame(callback: SaveFrameCallback) {
		val capture = pendingCapture.get()
		if (capture?.callback === callback) {
			pendingCapture.compareAndSet(capture, null)
		}
	}

	override fun requireMapInterface(): MapInterface = mapInterface ?: throw IllegalStateException("Map is not setup or already destroyed!")
}
