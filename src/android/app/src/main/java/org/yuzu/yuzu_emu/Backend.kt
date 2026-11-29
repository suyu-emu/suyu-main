// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

package org.yuzu.yuzu_emu

import android.graphics.Bitmap
import android.hardware.HardwareBuffer
import android.os.Handler
import android.os.HandlerThread
import android.os.MessageQueue.OnFileDescriptorEventListener
import android.os.ParcelFileDescriptor
import android.os.RemoteException
import android.system.Os
import android.view.SurfaceHolder
import java.io.FileDescriptor
import java.lang.ref.WeakReference

object Backend : HandlerThread("Backend"), OnFileDescriptorEventListener {

    lateinit var stub: BackendApi private set

    private val threadGroup = ThreadGroup("Backend")

    private val frontend = Frontend()

    private val dispatcher = FrontendDispatcher(frontend)

    private val messageFd = ThreadLocal<ParcelFileDescriptor>()

    private lateinit var fileDescriptorFd: ParcelFileDescriptor

    private lateinit var hardwareBufferFd: ParcelFileDescriptor

    private lateinit var vibratorFd: ParcelFileDescriptor

    private var surface = WeakReference<SurfaceHolder>(null)

    private fun recvHardwareBuffer(): HardwareBuffer? {
        return nativeRecvHardwareBuffer(hardwareBufferFd.fd)
    }

    fun sendFileDescriptor(fd: ParcelFileDescriptor) {
        nativeSendFileDescriptor(fileDescriptorFd.fd, fd.fd)
    }

    fun setSurface(surface: SurfaceHolder?) {
        Handler(looper).post {
            this.surface = WeakReference(surface)
        }
    }

    override fun onFileDescriptorEvents(fd: FileDescriptor, events: Int): Int {
        try {
            when (fd) {
                fileDescriptorFd.fileDescriptor -> {
                    val nativeFd = nativeRecvFileDescriptor(fileDescriptorFd.fd)
                    if (nativeFd < 0) {
                        YuzuApplication.application.exit()
                        return -1
                    }
                    val newFd = ParcelFileDescriptor.fromFd(nativeFd)
                    Thread(threadGroup) {
                        this.messageFd.set(newFd)
                        try {
                            serveCalls(newFd.fd)
                        } catch (e: RemoteException) {
                            e.printStackTrace()
                        }
                    }.start()
                }

                hardwareBufferFd.fileDescriptor -> {
                    recvHardwareBuffer()?.use {
                        this.surface.get()?.run {
                            if (surface.isValid) {
                                Bitmap.wrapHardwareBuffer(it, null)?.let { bitmap ->
                                    unlockCanvasAndPost(lockHardwareCanvas().apply {
                                        drawBitmap(bitmap, 0f, 0f, null)
                                    })
                                    bitmap.recycle()
                                }
                            }
                        }
                    }
                }

                vibratorFd.fileDescriptor -> {
                    val buffer = ByteArray(8)
                    Os.read(vibratorFd.fileDescriptor, buffer, 0, buffer.size)
                    val minTime = buffer[0].toUInt().or(buffer[1].toUInt().shl(8))
                    val maxTime = buffer[2].toUInt().or(buffer[3].toUInt().shl(8))
                    val minAmplitude = buffer[4].toUInt()
                    val maxAmplitude = buffer[6].toUInt()
                    YuzuApplication.application.vibrate(
                        ((minTime + maxTime).shr(1)).toLong(),
                        (minAmplitude + maxAmplitude).shr(1).toInt()
                    )
                }
            }
        } catch (e: Exception) {
            e.printStackTrace()
        } finally {
            looper.queue.addOnFileDescriptorEventListener(fd, events, this)
        }
        return 0
    }

    override fun onLooperPrepared() {
        val events = OnFileDescriptorEventListener.EVENT_INPUT
        val queue = this.looper.queue
        queue.addOnFileDescriptorEventListener(fileDescriptorFd.fileDescriptor, events, this)
        queue.addOnFileDescriptorEventListener(hardwareBufferFd.fileDescriptor, events, this)
        queue.addOnFileDescriptorEventListener(vibratorFd.fileDescriptor, events, this)
    }

    // Accepts calls from the backend on one of its per-thread sockets and
    // answers them with the frontend dispatcher.
    @kotlin.Throws(RemoteException::class)
    private fun serveCalls(fd: Int) {
        while (true) {
            val header = IntArray(2)
            val payload = nativeRecvMessage(fd, header)
            val code = header[0]
            if (code < 0) return
            if (code == 0) throw RemoteException("Backend disconnected")
            nativeSendMessage(fd, -code, dispatcher.dispatch(code, payload ?: ByteArray(0)))
        }
    }

    // Issues one backend call and blocks until its reply arrives. Calls from
    // the backend that arrive while waiting are served inline.
    @kotlin.Throws(RemoteException::class)
    fun transact(method: Int, request: ByteArray): ByteArray {
        val fd = messageFd.get()?.fd ?: let {
            val ret = arrayOf(ByteArray(0))
            NativeLibrary.postToMainLooper {
                ret[0] = transact(method, request)
            }
            return ret[0]
        }
        nativeSendMessage(fd, method, request)
        while (true) {
            val header = IntArray(2)
            val payload = nativeRecvMessage(fd, header)
            val code = header[0]
            if (code < 0) {
                if (code == -method) {
                    return payload ?: ByteArray(0)
                }
                throw RemoteException("Unexpected reply code $code")
            }
            if (code == 0) throw RemoteException("Backend disconnected")
            nativeSendMessage(fd, -code, dispatcher.dispatch(code, payload ?: ByteArray(0)))
        }
    }

    @Synchronized
    fun getThreadById(id: Long): Thread? {
        val count = threadGroup.activeCount()
        if (count < 1) return null
        val threads: Array<Thread?> = Array(count) { null }
        threadGroup.enumerate(threads)
        threads.all {
            it?.apply {
                if (this.id == id) {
                    return@getThreadById this
                }
            }
            true
        }
        return null
    }

    fun initialize(fd: ParcelFileDescriptor): Backend {
        this.fileDescriptorFd = fd
        this.hardwareBufferFd = ParcelFileDescriptor.fromFd(nativeRecvFileDescriptor(fd.fd))
        this.vibratorFd = ParcelFileDescriptor.fromFd(nativeRecvFileDescriptor(fd.fd))
        this.stub = BackendApi { method, request -> transact(method, request) }
        return this
    }

    fun handleException(e: Exception) {
        e.printStackTrace()
        NativeLibrary.stopMainLooper(-1)
        YuzuApplication.application.exit()
    }
}
