/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

package io.openmobilemaps.mapscore.graphics

import android.graphics.SurfaceTexture
import android.opengl.*
import android.util.Log
import io.openmobilemaps.mapscore.BuildConfig
import io.openmobilemaps.mapscore.shared.map.PerformanceLoggerInterface
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import javax.microedition.khronos.egl.*
import javax.microedition.khronos.egl.EGLConfig
import javax.microedition.khronos.egl.EGLContext
import javax.microedition.khronos.egl.EGLDisplay
import javax.microedition.khronos.egl.EGLSurface
import javax.microedition.khronos.opengles.GL
import javax.microedition.khronos.opengles.GL10
import kotlin.math.max
import kotlin.math.min

class GLThread constructor(
	var onDrawCallback: (() -> Unit)? = null,
	var onResumeCallback: (() -> Unit)? = null,
	var onPauseCallback: (() -> Unit)? = null,
	var onFinishingCallback: (() -> Unit)? = null,
	val usePbufferSurface: Boolean = false,
	val onRenderRequested: (() -> Unit)? = null
) :
	Thread(TAG) {

	companion object {
		private const val TAG = "GLThread"

		private const val LOG_TAG_DRAW_FRAME = "$TAG->onDrawFrame"

		private const val EGL_OPENGL_ES3_BIT = 0x00000040

		private const val PAUSE_RENDER_INTERVAL = 30000L
		private const val BREAK_RENDER_INTERVAL = 1000L
		private const val BREAK_MIN_FINISH_MS = BREAK_RENDER_INTERVAL / 2

		const val MAX_NUM_GRAPHICS_PRE_TASKS = 16

        private val defaultConfig = intArrayOf(
			EGL10.EGL_RENDERABLE_TYPE,
			EGL_OPENGL_ES3_BIT,
			EGL10.EGL_RED_SIZE, 8,
			EGL10.EGL_GREEN_SIZE, 8,
			EGL10.EGL_BLUE_SIZE, 8,
			EGL10.EGL_ALPHA_SIZE, 8,
			EGL10.EGL_DEPTH_SIZE, 24,
			EGL10.EGL_STENCIL_SIZE, 8,
			EGL10.EGL_NONE
		)
		private val defaultConfigFallback = intArrayOf(
			EGL10.EGL_RENDERABLE_TYPE,
			EGL_OPENGL_ES3_BIT,
			EGL10.EGL_RED_SIZE, 8,
			EGL10.EGL_GREEN_SIZE, 8,
			EGL10.EGL_BLUE_SIZE, 8,
			EGL10.EGL_ALPHA_SIZE, 8,
			EGL10.EGL_DEPTH_SIZE, 16,
			EGL10.EGL_STENCIL_SIZE, 8,
			EGL10.EGL_NONE
		)
		private val msaaConfig = intArrayOf(
			EGL10.EGL_RENDERABLE_TYPE,
			EGL_OPENGL_ES3_BIT,
			EGL10.EGL_RED_SIZE, 8,
			EGL10.EGL_GREEN_SIZE, 8,
			EGL10.EGL_BLUE_SIZE, 8,
			EGL10.EGL_ALPHA_SIZE, 8,
			EGL10.EGL_DEPTH_SIZE, 24,
			EGL10.EGL_STENCIL_SIZE, 8,
			EGL10.EGL_SAMPLE_BUFFERS, 1,
			EGL10.EGL_SAMPLES, 4,
			EGL10.EGL_NONE
		)
		private val msaaConfigFallback = intArrayOf(
			EGL10.EGL_RENDERABLE_TYPE,
			EGL_OPENGL_ES3_BIT,
			EGL10.EGL_RED_SIZE, 8,
			EGL10.EGL_GREEN_SIZE, 8,
			EGL10.EGL_BLUE_SIZE, 8,
			EGL10.EGL_ALPHA_SIZE, 8,
			EGL10.EGL_DEPTH_SIZE, 16,
			EGL10.EGL_STENCIL_SIZE, 8,
			EGL10.EGL_SAMPLE_BUFFERS, 1,
			EGL10.EGL_SAMPLES, 4,
			EGL10.EGL_NONE
		)
	}

	val runNotifier = Object()
	var glRunList = ConcurrentLinkedQueue<() -> Unit>()
	val isDirty = AtomicBoolean(false)
	val lastDirtyTimestamp = AtomicLong(0)
	var hasFinishedSinceDirty = false

	var enforcedFinishInterval: Int? = null
	private var currentFrameIndex = 0

	@Volatile var renderer: GLSurfaceView.Renderer? = null
	@Volatile var surface: SurfaceTexture? = null

	var useMSAA: Boolean = false
	@Volatile var targetFrameRate = -1
		set(value) {
			synchronized(runNotifier) {
				if (field != value) {
					field = value
					nextRenderDueNanos = 0L
				}
			}
		}

	var performanceLoggers: List<PerformanceLoggerInterface>? = null

	@Volatile private var finished = false
	@Volatile private var isPaused = true
	private var waitingForFrame = false
	private var frameAvailable = false
	private var nextRenderDueNanos = 0L
	private var egl: EGL10? = null
	private var eglDisplay: EGLDisplay? = null
	private var eglConfig: EGLConfig? = null
	private var eglContext: EGLContext? = null
	private var eglSurface: EGLSurface? = null
	private var gl: GL? = null
	@Volatile private var width = 0
	@Volatile private var height = 0

	@Volatile
	private var surfaceInvalidated = true

	override fun run() {
		try {
			if (!initGL()) {
				Log.e(TAG, "Couldn't properly initialize GL environment on run!")
				return
			}

			val gl10 = gl as GL10?
			val renderer = this.renderer
			if (renderer == null) {
				Log.e(TAG, "No renderer attached to GlThread!")
				return
			}
			renderer.apply {
				onSurfaceCreated(gl10, eglConfig)
				onSurfaceChanged(gl10, width, height)
			}

			if (!isPaused) {
				onResumeCallback?.invoke()
				isDirty.set(true)
			}

			while (!finished) {
				if (!shouldKeepRendering() || isPaused) {
					var wasPaused = false
					do {
						var firstPause = false
						if (isPaused && !wasPaused) {
							onPauseCallback?.invoke()
							wasPaused = true
							firstPause = true
						}
						var finishDuration = 0L
						if (!(finished || surface == null) && (firstPause || !hasFinishedSinceDirty)) {
							finishDuration = System.currentTimeMillis()
							GLES32.glFinish()
							hasFinishedSinceDirty = true
							finishDuration = System.currentTimeMillis() - finishDuration
						}

						try {
							if (!finished && finishDuration < BREAK_RENDER_INTERVAL) {
								synchronized(runNotifier) {
									val shouldWait = if (isPaused) wasPaused else !shouldKeepRendering()
									if (!finished && shouldWait) {
										runNotifier.wait(if (isPaused) PAUSE_RENDER_INTERVAL else BREAK_RENDER_INTERVAL - finishDuration)
									}
								}
							}
						} catch (e: InterruptedException) {
							e.printStackTrace()
						}
					} while (isPaused && !finished)
					if (finished) {
						break
					} else if (wasPaused) {
						onResumeCallback?.invoke()
					}
					if (onRenderRequested != null) {
						synchronized(runNotifier) {
							nextRenderDueNanos = 0L
							isDirty.set(true)
						}
						onRenderRequested.invoke()
					}
				}

				if (!awaitFramePermission()) {
					continue
				}

				val timestampStartRender = System.nanoTime()
				if (surfaceInvalidated) {
					if (!createSurfaceAndMakeCurrent()) {
						continue
					}
					renderer?.onSurfaceChanged(gl10, width, height)
					surfaceInvalidated = false
				}
				checkCurrent()
				var i = 0
				while (glRunList.isNotEmpty() && i < MAX_NUM_GRAPHICS_PRE_TASKS) {
					glRunList.poll()?.invoke()
					i++
				}

				performanceLoggers?.forEach { it.startLog(LOG_TAG_DRAW_FRAME) }
				renderer?.onDrawFrame(gl10)
				if (BuildConfig.DEBUG) {
					GLES32.glGetError().let {
						if (it != GLES32.GL_NO_ERROR) {
							Log.e(TAG, "OpenGL Render Error: $it")
						}
					}
				}
				performanceLoggers?.forEach { it.endLog(LOG_TAG_DRAW_FRAME) }

				if (surface != null) {
					if (egl?.eglSwapBuffers(eglDisplay, eglSurface) != true) {
						throw RuntimeException("Cannot swap buffers")
					}
				}

				if (!finished) {
					enforcedFinishInterval?.let { interval ->
						if (currentFrameIndex++ >= interval) {
							GLES32.glFinish()
							currentFrameIndex = 0
						}
					}
				}

				onDrawCallback?.invoke()

				val frameRate = targetFrameRate
				if (onRenderRequested == null && !finished && frameRate > 0) {
					val renderTime = (System.nanoTime() - timestampStartRender) / 1000000
					try {
						val sleepTime = max(0, 1000 / min(1000, frameRate) - renderTime)
						if (sleepTime > 0) sleep(sleepTime)
					} catch (e: InterruptedException) {
						// Ignore
					}
				}
			}
		} finally {
			onPauseCallback?.invoke()
			onPauseCallback = null
			onFinishingCallback?.invoke()
			onFinishingCallback = null
			onResumeCallback = null
			finishGL()
		}
	}

	private fun awaitFramePermission(): Boolean {
		if (onRenderRequested == null) {
			isDirty.set(false)
			return true
		}

		synchronized(runNotifier) {
			waitingForFrame = true
			try {
				while (!frameAvailable && !isPaused && !finished && shouldKeepRendering()) {
					runNotifier.wait()
				}
			} catch (e: InterruptedException) {
				e.printStackTrace()
			} finally {
				waitingForFrame = false
			}

			val shouldRender = frameAvailable && !isPaused && !finished
			frameAvailable = false
			if (shouldRender) {
				isDirty.set(false)
			}

			return shouldRender
		}
	}

	private fun destroySurface() {
		val egl = egl
		val display = eglDisplay
		val surface = eglSurface

		if (egl != null && display != null && display !== EGL10.EGL_NO_DISPLAY
			&& surface != null && surface !== EGL10.EGL_NO_SURFACE
		) {
			egl.eglMakeCurrent(display, EGL10.EGL_NO_SURFACE, EGL10.EGL_NO_SURFACE, EGL10.EGL_NO_CONTEXT)
			egl.eglDestroySurface(display, surface)
		}

		eglSurface = null
	}

	/**
	 * Create an egl surface for the current SurfaceHolder surface. If a surface
	 * already exists, destroy it before creating the new surface.
	 * Also binds context and surfaces to current renderng thread.
	 * @return true if the surface was created successfully.
	 */
	fun createSurfaceAndMakeCurrent(): Boolean {
		/*
		 * Check preconditions.
		 */
		if (egl == null) {
			Log.e(TAG, "egl not initialized when creating surface!")
			return false
		}
		if (eglDisplay == null) {
			Log.e(TAG, "eglDisplay not initialized when creating surface!")
			return false
		}
		if (eglConfig == null) {
			Log.e(TAG, "eglConfig not initialized when creating surface!")
			return false
		}
		if (eglContext == null || eglContext === EGL10.EGL_NO_CONTEXT) {
			Log.e(TAG, "eglContext not valid when creating surface!")
			return false
		}

		/*
		 *  The window size has changed, so we need to create a new
		 *  surface.
		 */
		destroySurface()

		/*
		 * Create an EGL surface we can render into.
		 */
		if (usePbufferSurface) {
			/*
			*   Create a matching surface
			 */
			val surfAttr = intArrayOf(
				EGL10.EGL_WIDTH, width,
				EGL10.EGL_HEIGHT, height,
				EGL10.EGL_NONE
			)
			eglSurface = egl?.eglCreatePbufferSurface(eglDisplay, eglConfig, surfAttr)
		} else {
			if (surface != null) {
				eglSurface = try {
					egl?.eglCreateWindowSurface(eglDisplay, eglConfig, surface, null)
				} catch (e: IllegalArgumentException) {
					// This exception indicates that the surface flinger surface
					// is not valid. This can happen if the surface flinger surface has
					// been torn down, but the application has not yet been
					// notified via SurfaceHolder.Callback.surfaceDestroyed.
					// In theory the application should be notified first,
					// but in practice sometimes it is not. See b/4588890
					Log.e(TAG, "eglCreateWindowSurface", e)
					return false
				}
			} else {
				return false
			}
		}

		if (eglSurface == null || eglSurface === EGL10.EGL_NO_SURFACE) {
			val error = egl!!.eglGetError()
			if (error == EGL10.EGL_BAD_NATIVE_WINDOW) {
				Log.e(TAG, "createWindowSurface returned EGL_BAD_NATIVE_WINDOW.")
			}
			return false
		}

		/*
		 * Before we can issue GL commands, we need to make sure
		 * the context is current and bound to a surface.
		 */
		if (egl?.eglMakeCurrent(eglDisplay, eglSurface, eglSurface, eglContext) != true) {
			/*
			 * Could not make the context current, probably because the underlying
			 * SurfaceView surface has been destroyed.
			 */
			Log.e(
				TAG,
				"eglMakeCurrent failed " + (egl?.let { GLUtils.getEGLErrorString(it.eglGetError()) } ?: " - egl is null"))
			return false
		}
		return true
	}

	private fun checkCurrent() {
		val egl = egl ?: throw IllegalStateException("EGL is null")
		if (eglContext != egl.eglGetCurrentContext() || eglSurface != egl.eglGetCurrentSurface(EGL10.EGL_DRAW)) {
			checkEglError()
			if (!egl.eglMakeCurrent(eglDisplay, eglSurface, eglSurface, eglContext)) {
				throw RuntimeException("eglMakeCurrent failed " + GLUtils.getEGLErrorString(egl.eglGetError()))
			}
			checkEglError()
		}
	}

	private fun checkEglError() {
		val egl = egl ?: throw IllegalStateException("CheckEglError: EGL is null")
		val error = egl.eglGetError()
		if (error != EGL10.EGL_SUCCESS) {
			Log.e("PanTextureView", "EGL error = 0x" + Integer.toHexString(error))
		}
	}

	private fun finishGL() {
		destroySurface()

		val egl = egl
		val display = eglDisplay
		val context = eglContext
		if (egl != null && display != null && context != null && context !== EGL10.EGL_NO_CONTEXT) {
			egl.eglDestroyContext(display, context)
		}
		if (egl != null && display != null && display !== EGL10.EGL_NO_DISPLAY) {
			egl.eglTerminate(display)
		}

		eglSurface = null
		eglContext = null
		eglDisplay = null
		this.egl = null
		surface?.release()
		surface = null
	}

	private fun initGL(): Boolean {
		val egl = (EGLContext.getEGL() as EGL10)
		this.egl = egl
		eglDisplay = egl.eglGetDisplay(EGL10.EGL_DEFAULT_DISPLAY)
		if (eglDisplay == null || eglDisplay === EGL10.EGL_NO_DISPLAY) {
			Log.e(TAG, "eglGetDisplay failed " + GLUtils.getEGLErrorString(egl.eglGetError()))
			return false
		}
		val version = IntArray(2)
		if (!egl.eglInitialize(eglDisplay, version)) {
			Log.e(TAG, "eglInitialize failed " + GLUtils.getEGLErrorString(egl.eglGetError()))
			return false
		}
		eglConfig = chooseEglConfig(egl)
		if (eglConfig == null) {
			Log.e(TAG, "eglConfig not initialized")
			return false
		}
		eglContext = createContext(egl, eglDisplay, eglConfig)?.also {
			if (it !== EGL10.EGL_NO_CONTEXT) {
				gl = it.gl
			}
		}

		while (!finished) {
			val attemptedSurface = surface

			if (createSurfaceAndMakeCurrent()) {
				val glVersion = IntArray(2)
				GLES32.glGetIntegerv(GLES32.GL_MAJOR_VERSION, glVersion, 0)
				GLES32.glGetIntegerv(GLES32.GL_MINOR_VERSION, glVersion, 1)
				if (glVersion[0] != 3 || glVersion[1] != 2) {
					Log.e(TAG, "OpenGL ES 3.2. is not supported on this device! (${glVersion[0]}.${glVersion[1]})")
				}
				return true
			}

			if (usePbufferSurface || (attemptedSurface != null && surface === attemptedSurface)) {
				return false
			}

			synchronized(runNotifier) {
				while (!finished && surface === attemptedSurface) {
					runNotifier.wait()
				}
			}
		}

		return false
	}

	fun createContext(egl: EGL10, eglDisplay: EGLDisplay?, eglConfig: EGLConfig?): EGLContext? {
		val attrib_list = intArrayOf(EGL14.EGL_CONTEXT_CLIENT_VERSION, 3, EGL10.EGL_NONE)
		return egl.eglCreateContext(eglDisplay, eglConfig, EGL10.EGL_NO_CONTEXT, attrib_list)
	}

	private fun chooseEglConfig(egl: EGL10): EGLConfig? {
		var config: EGLConfig? = null
		for (configSpec in getEglConfigs(useMSAA)) {
			val configsCount = IntArray(1)
			val configs = arrayOfNulls<EGLConfig>(1)
			egl.eglChooseConfig(eglDisplay, configSpec, configs, 1, configsCount)
			if (configsCount[0] > 0) {
				config = configs[0]
				break
			} else {
				Log.e(TAG, "iterative eglChooseConfig step failed " + GLUtils.getEGLErrorString(egl.eglGetError()))
			}
		}
		return config
	}

	private fun getEglConfigs(useMSAA: Boolean = false): Array<IntArray> {
		return if (useMSAA) arrayOf(msaaConfig, msaaConfigFallback, defaultConfig, defaultConfigFallback)
		else arrayOf(defaultConfig, defaultConfigFallback)
	}

	fun finish() {
		synchronized(runNotifier) {
			finished = true
			frameAvailable = false
			runNotifier.notify()
		}
	}

	fun doPause(clearSurface: Boolean = false) {
		synchronized(runNotifier) {
			isPaused = true
			frameAvailable = false
			if (clearSurface) {
				surface = null
				surfaceInvalidated = true
			}
			runNotifier.notify()
		}
	}

	fun doResume() {
		synchronized(runNotifier) {
			isPaused = false
			nextRenderDueNanos = 0L
		}
		requestRender()
	}

	fun queueEvent(clearQueueIfNotRunning: Boolean = false, r: () -> Unit) {
		if (clearQueueIfNotRunning && !isAlive) {
			glRunList.clear()
		} else {
			glRunList.add(r)
			requestRender()
		}
	}

	fun requestRender() {
		synchronized(runNotifier) {
			lastDirtyTimestamp.set(System.currentTimeMillis())
			hasFinishedSinceDirty = false
			isDirty.set(true)
			runNotifier.notify()
		}
		onRenderRequested?.invoke()
	}

	internal fun signalFrameAndCheckShouldContinue(frameTimeNanos: Long): Boolean {
		synchronized(runNotifier) {
			if (finished || isPaused || surface == null) {
				return false
			}
			if (!shouldKeepRendering()) {
				if (waitingForFrame) {
					runNotifier.notify()
				}
				return false
			}
			if (waitingForFrame && !frameAvailable) {
				val frameRate = targetFrameRate
				if (frameRate > 0) {
					if (nextRenderDueNanos == 0L) {
						nextRenderDueNanos = frameTimeNanos
					}
					if (frameTimeNanos < nextRenderDueNanos) {
						return true
					}

					val renderIntervalNanos = (1_000_000_000L / frameRate).coerceAtLeast(1L)
					val elapsedIntervals = (frameTimeNanos - nextRenderDueNanos) / renderIntervalNanos
					nextRenderDueNanos += (elapsedIntervals + 1) * renderIntervalNanos
				}

				frameAvailable = true
				runNotifier.notify()
			}
			return true
		}
	}

	private fun shouldKeepRendering(): Boolean {
		return isDirty.get() || glRunList.isNotEmpty() || System.currentTimeMillis() - lastDirtyTimestamp.get() <= BREAK_MIN_FINISH_MS
	}

	@Synchronized
	fun onWindowResize(w: Int, h: Int) {
		width = w
		height = h
		surfaceInvalidated = true
		requestRender()
	}

}
