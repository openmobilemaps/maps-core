/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

package io.openmobilemaps.mapscore.map.view

import android.content.Context
import android.opengl.GLSurfaceView
import android.util.AttributeSet
import android.view.MotionEvent
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleObserver
import androidx.lifecycle.OnLifecycleEvent
import androidx.lifecycle.coroutineScope
import io.openmobilemaps.mapscore.graphics.GlTextureView
import io.openmobilemaps.mapscore.map.layers.TiledRasterLayer
import io.openmobilemaps.mapscore.map.layers.TiledVectorLayer
import io.openmobilemaps.mapscore.map.loader.NetworkMonitor
import io.openmobilemaps.mapscore.map.scheduling.AndroidSchedulerCallback
import io.openmobilemaps.mapscore.map.util.MapViewInterface
import io.openmobilemaps.mapscore.map.util.SaveFrameCallback
import io.openmobilemaps.mapscore.map.util.SaveFrameSpec
import io.openmobilemaps.mapscore.map.util.SaveFrameUtil
import io.openmobilemaps.mapscore.shared.graphics.common.Color
import io.openmobilemaps.mapscore.shared.graphics.common.Vec2F
import io.openmobilemaps.mapscore.shared.graphics.common.Vec2I
import io.openmobilemaps.mapscore.shared.map.*
import io.openmobilemaps.mapscore.shared.map.controls.TouchAction
import io.openmobilemaps.mapscore.shared.map.controls.TouchEvent
import io.openmobilemaps.mapscore.shared.map.controls.TouchHandlerInterface
import io.openmobilemaps.mapscore.shared.map.coordinates.CoordinateConversionHelperInterface
import io.openmobilemaps.mapscore.shared.map.scheduling.TaskInterface
import io.openmobilemaps.mapscore.shared.map.scheduling.ThreadPoolScheduler
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import java.util.concurrent.atomic.AtomicBoolean
import javax.microedition.khronos.egl.EGLConfig
import javax.microedition.khronos.opengles.GL10
import kotlin.collections.ArrayList

open class MapView @JvmOverloads constructor(context: Context, attrs: AttributeSet? = null, defStyleAttr: Int = 0) :
	GlTextureView(context, attrs, defStyleAttr), GLSurfaceView.Renderer, AndroidSchedulerCallback, LifecycleObserver,
	MapViewInterface {

	var mapInterface: MapInterface? = null
		private set

	private var touchHandlerDispatcher = Dispatchers.Default.limitedParallelism(1)
	private var touchHandler: TouchHandlerInterface? = null
	private val activeTouchIds = ArrayList<Int>()
	private var touchDisabled = false

	private val saveFrame: AtomicBoolean = AtomicBoolean(false)
	private var saveFrameSpec: SaveFrameSpec? = null
	private var saveFrameCallback: SaveFrameCallback? = null

	protected var lifecycle: Lifecycle? = null
	private var lifecycleResumed = false
	private val mapViewStateMutable = MutableStateFlow(MapViewState.UNINITIALIZED)
	val mapViewState = mapViewStateMutable.asStateFlow()

	open fun setupMap(mapConfig: MapConfig, density: Float = resources.displayMetrics.xdpi, useMSAA: Boolean = false, is3D: Boolean = false) {
		configureGL(useMSAA)
		setRenderer(this)
		val scheduler = ThreadPoolScheduler.create()
		val mapInterface = MapInterface.createWithOpenGl(
			mapConfig,
			scheduler,
			density,
			is3D
		)
		mapInterface.setCallbackHandler(object : MapCallbackInterface() {
			override fun invalidate() {
				requestRender()
			}

			override fun onMapResumed() {
				updateMapViewState(MapViewState.RESUMED)
			}
		})
		mapBackgroundColor = Color(1f, 1f, 1f, 1f)
		mapInterface.setBackgroundColor(mapBackgroundColor)
		touchHandler = mapInterface.getTouchHandler()
		this.mapInterface = mapInterface
		mapInterface.setNetworkMonitor(NetworkMonitor.getShared(context))
		updateMapViewState(MapViewState.INITIALIZED)
	}

	fun registerLifecycle(lifecycle: Lifecycle) {
		lifecycle.addObserver(this)
		this.lifecycle = lifecycle
	}

	override fun onSurfaceCreated(gl: GL10?, config: EGLConfig?) {
		requireMapInterface().getRenderingContext().onSurfaceCreated()
	}

	override fun onSurfaceChanged(gl: GL10?, width: Int, height: Int) {
		requireMapInterface().setViewportSize(Vec2I(width, height))
	}

	override fun onDrawFrame(gl: GL10?) {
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
		if (saveFrame.getAndSet(false)) {
			saveFrame()
		}
	}

	override fun scheduleOnGlThread(task: TaskInterface) {
		queueEvent { task.run() }
	}

	@OnLifecycleEvent(Lifecycle.Event.ON_RESUME)
	open fun onResume() {
		lifecycleResumed = true
		resumeGlThread()
	}

	@OnLifecycleEvent(Lifecycle.Event.ON_PAUSE)
	open fun onPause() {
		lifecycleResumed = false
		pauseGlThread()
	}

	@OnLifecycleEvent(Lifecycle.Event.ON_DESTROY)
	open fun onDestroy() {
		destroy()
	}

	fun destroy() {
		if (mapViewStateMutable.value == MapViewState.DESTROYED) return

		lifecycle?.removeObserver(this)
		lifecycle = null
		lifecycleResumed = false
		updateMapViewState(MapViewState.DESTROYED)
		mapInterface?.setCallbackHandler(null)
		finishGlThread()
	}

	override fun onGlThreadResume() {
		if (lifecycleResumed) {
			requireMapInterface().getRenderingContext().asOpenGlRenderingContext()?.resume()
			requireMapInterface().resume()
		}
	}

	override fun onGlThreadPause() {
		if (mapViewStateMutable.value != MapViewState.PAUSED) {
			updateMapViewState(MapViewState.PAUSED)
			requireMapInterface().getRenderingContext().asOpenGlRenderingContext()?.pause()
			requireMapInterface().pause()
		}
	}

	override fun onGlThreadFinishing() {
		if (mapViewState.value == MapViewState.DESTROYED) {
			val map = mapInterface
			setRenderer(null)
			mapInterface = null
			touchHandler = null
			map?.destroy()
		}
	}

	fun setTouchEnabled(enabled: Boolean) {
		touchDisabled = !enabled
	}

	override fun onTouchEvent(event: MotionEvent?): Boolean {
		if (event == null || touchDisabled) {
			return false
		}

		val action: TouchAction? = when (event.actionMasked) {
			MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> TouchAction.DOWN
			MotionEvent.ACTION_MOVE -> TouchAction.MOVE
			MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> TouchAction.UP
			MotionEvent.ACTION_CANCEL -> TouchAction.CANCEL
			else -> null
		}

		if (action != null) {
			val direct = event.isFromSource(android.view.InputDevice.SOURCE_TOUCHSCREEN)
			val pointers = ArrayList<Vec2F>(event.pointerCount)
			if (direct) {
				if (event.actionMasked == MotionEvent.ACTION_DOWN) activeTouchIds.clear()
				if (action == TouchAction.DOWN) activeTouchIds.add(event.getPointerId(event.actionIndex))
				if (action == TouchAction.UP) activeTouchIds.remove(event.getPointerId(event.actionIndex))
				if (action == TouchAction.CANCEL) activeTouchIds.clear()
				for (id in activeTouchIds) {
					val index = event.findPointerIndex(id)
					if (index >= 0) pointers.add(Vec2F(event.getX(index), event.getY(index)))
				}
			} else {
				for (i in 0 until event.pointerCount) pointers.add(Vec2F(event.getX(i), event.getY(i)))
			}
			val scale = if (direct) resources.displayMetrics.density else null
			lifecycle?.coroutineScope?.launch(touchHandlerDispatcher) {
				touchHandler?.onTouchEvent(TouchEvent(pointers, 0.0F, action, scale))
			}
		}

		return true
	}

	private var mapBackgroundColor = Color(1f, 1f, 1f, 1f)

	/** Last clear color set through this MapView (use this API rather than its raw map interface). */
	fun getMapBackgroundColor(): Color = mapBackgroundColor

	override fun setBackgroundColor(color: Color) {
		mapBackgroundColor = color
		requireMapInterface().setBackgroundColor(color)
	}

	override fun addLayer(layer: LayerInterface) {
		requireMapInterface().addLayer(layer)
	}

	fun addLayer(layer: TiledRasterLayer) {
		requireMapInterface().addLayer(layer.layerInterface())
	}

	fun addLayer(layer: TiledVectorLayer) {
		layer.layerInterface()?.let { requireMapInterface().addLayer(it) }
	}

	override fun insertLayerAt(layer: LayerInterface, at: Int) {
		requireMapInterface().insertLayerAt(layer, at)
	}

	fun insertLayerAt(layer: TiledRasterLayer, at: Int) {
		requireMapInterface().insertLayerAt(layer.layerInterface(), at)
	}

	fun insertLayerAt(layer: TiledVectorLayer, at: Int) {
		layer.layerInterface()?.let { requireMapInterface().insertLayerAt(it, at) }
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

	fun removeLayer(layer: TiledRasterLayer) {
		requireMapInterface().removeLayer(layer.layerInterface())
	}

	fun removeLayer(layer: TiledVectorLayer) {
		layer.layerInterface()?.let { requireMapInterface().removeLayer(it) }
	}

	override fun getCamera(): MapCameraInterface {
		return requireMapInterface().getCamera()
	}

	override fun getCoordinateConversionHelper(): CoordinateConversionHelperInterface {
		return requireMapInterface().getCoordinateConverterHelper()
	}

	fun setPerformanceLoggers(performanceLoggers: List<PerformanceLoggerInterface>, captureGlDrawFrame: Boolean = false) {
		if (captureGlDrawFrame) {
			super.setPerformanceLoggers(performanceLoggers)
		}
		requireMapInterface().setPerformanceLoggers(performanceLoggers.toCollection(ArrayList()))
	}

	fun saveFrame(saveFrameSpec: SaveFrameSpec, saveFrameCallback: SaveFrameCallback) {
		this.saveFrameSpec = saveFrameSpec
		this.saveFrameCallback = saveFrameCallback
		saveFrame.set(true)
		invalidate()
	}

	private fun saveFrame() {
		val callback = saveFrameCallback ?: return
		val spec = saveFrameSpec ?: return
		saveFrameCallback = null
		saveFrameSpec = null
		SaveFrameUtil.saveCurrentFrame(Vec2I(width, height), spec, callback)
	}

	private fun updateMapViewState(state: MapViewState) {
		if (mapViewStateMutable.value == MapViewState.DESTROYED) {
			return
		}
		mapViewStateMutable.value = state
		onMapViewStateUpdated(mapViewStateMutable.value)
	}

	protected open fun onMapViewStateUpdated(state: MapViewState) {}

	override fun requireMapInterface(): MapInterface = mapInterface ?: throw IllegalStateException("Map is not setup or already destroyed!")
}
