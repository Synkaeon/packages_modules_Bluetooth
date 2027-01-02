// SPDX-License-Identifier: Apache-2.0

package com.android.bluetooth.btservice

import android.Manifest.permission.BLUETOOTH_CONNECT
import android.Manifest.permission.BLUETOOTH_PRIVILEGED
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothSocket.TYPE_L2CAP
import android.bluetooth.BluetoothSocket.TYPE_LE
import android.bluetooth.BluetoothSocketSettings.DATA_PATH_HARDWARE_OFFLOAD
import android.bluetooth.BluetoothSocketSettings.DATA_PATH_NO_OFFLOAD
import android.content.AttributionSource
import android.content.pm.ApplicationInfo
import android.content.pm.PackageManager
import android.os.Binder
import android.os.ParcelUuid
import android.os.UserHandle
import android.permission.PermissionManager
import androidx.test.filters.SmallTest
import com.android.bluetooth.mockGetSystemService
import com.android.tests.bluetooth.BluetoothTestRunner
import com.android.tests.bluetooth.MockitoRule
import com.google.common.truth.Truth.assertThat
import java.util.UUID
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.mockito.kotlin.any
import org.mockito.kotlin.doAnswer
import org.mockito.kotlin.doReturn
import org.mockito.kotlin.doThrow
import org.mockito.kotlin.mock
import org.mockito.kotlin.whenever

@SmallTest
@RunWith(BluetoothTestRunner::class)
class BluetoothSocketManagerBinderTest {
    @get:Rule val mockitoRule = MockitoRule()

    private val service = mock<AdapterService>()
    private val pm = mock<PackageManager>()
    private val source = mock<AttributionSource>()
    private val device = mock<BluetoothDevice>()
    private val uuid = ParcelUuid(UUID(0, 0))
    private val caller = Binder.getCallingUid()
    private val app = ApplicationInfo()
    private val binder = BluetoothSocketManagerBinder(service)
    private val flags = mutableListOf<Int>()
    private val ports = mutableListOf<Int>()

    @Before
    fun setUp() {
        val permission = mock<PermissionManager>()
        service.mockGetSystemService(permission)
        doReturn(PermissionManager.PERMISSION_GRANTED)
            .whenever(permission)
            .checkPermissionForPreflight(BLUETOOTH_CONNECT, source)
        doReturn(HELPER).whenever(source).packageName
        doReturn(caller).whenever(source).uid
        doReturn(PackageManager.PERMISSION_GRANTED)
            .whenever(service)
            .checkCallingOrSelfPermission(BLUETOOTH_PRIVILEGED)
        doReturn(service)
            .whenever(service)
            .createContextAsUser(UserHandle.getUserHandleForUid(caller), 0)
        doReturn(pm).whenever(service).packageManager
        doReturn(arrayOf(HELPER)).whenever(pm).getPackagesForUid(caller)
        app.uid = caller
        app.flags = ApplicationInfo.FLAG_SYSTEM
        doReturn(app).whenever(pm).getApplicationInfo(HELPER, 0)
        doReturn(PackageManager.SIGNATURE_MATCH).whenever(pm).checkSignatures("android", HELPER)
        doReturn("11:22:33:44:55:66").whenever(device).address
        doReturn(device.address).whenever(service).getBrEdrAddress(device)
        doReturn(true).whenever(service).isLeCocSocketOffloadSupported
        val sockets = mock<AdapterNativeInterface>()
        doReturn(sockets).whenever(service).native
        doAnswer {
                flags.add(it.getArgument<Int>(4))
                ports.add(it.getArgument<Int>(3))
                -1
            }
            .whenever(sockets)
            .connectSocket(
                any(),
                any(),
                any(),
                any(),
                any(),
                any(),
                any(),
                any(),
                any(),
                any(),
                any(),
            )
        doAnswer {
                flags.add(it.getArgument<Int>(4))
                -1
            }
            .whenever(sockets)
            .createSocketChannel(
                any(),
                any(),
                any(),
                any(),
                any(),
                any(),
                any(),
                any(),
                any(),
                any(),
                any(),
            )
    }

    private fun connect(port: Int = PSM) {
        binder.connectSocket(device, TYPE_L2CAP, uuid, port, INPUT, source)
    }

    private fun connectWithPath(type: Int, port: Int, path: Int) {
        binder.connectSocketWithOffload(device, type, uuid, port, INPUT, path, "", 0, 0, 0, source)
    }

    @Test
    fun onlyClassicSoftwareClientGetsPrivateFlag() {
        connect()
        connectWithPath(TYPE_L2CAP, PSM, DATA_PATH_NO_OFFLOAD)
        connect(0x1003)
        connectWithPath(TYPE_LE, PSM, DATA_PATH_HARDWARE_OFFLOAD)
        binder.createSocketChannel(TYPE_L2CAP, "", uuid, PSM, INPUT, source)
        binder.createSocketChannelWithOffload(
            TYPE_LE,
            "",
            uuid,
            PSM,
            INPUT,
            DATA_PATH_HARDWARE_OFFLOAD,
            "",
            0,
            0,
            0,
            source,
        )
        assertThat(flags)
            .containsExactly(TRUSTED, TRUSTED, PUBLIC, PUBLIC, PUBLIC, PUBLIC)
            .inOrder()
    }

    @Test
    fun suppliedAttributionAndFlagsCannotGrantTrust() {
        doReturn(arrayOf("other")).whenever(pm).getPackagesForUid(caller)
        connect()
        doReturn(arrayOf(HELPER, "other")).whenever(pm).getPackagesForUid(caller)
        connectWithPath(TYPE_L2CAP, PSM, DATA_PATH_NO_OFFLOAD)
        doReturn(arrayOf(HELPER)).whenever(pm).getPackagesForUid(caller)
        app.uid = caller + 1
        connect()
        app.uid = caller
        app.flags = 0
        connect()
        app.flags = ApplicationInfo.FLAG_SYSTEM
        doReturn(PackageManager.SIGNATURE_NO_MATCH).whenever(pm).checkSignatures("android", HELPER)
        connect()
        doReturn(PackageManager.SIGNATURE_MATCH).whenever(pm).checkSignatures("android", HELPER)
        doReturn(PackageManager.PERMISSION_DENIED)
            .whenever(service)
            .checkCallingOrSelfPermission(BLUETOOTH_PRIVILEGED)
        connect()
        assertThat(flags).containsExactly(PUBLIC, PUBLIC, PUBLIC, PUBLIC, PUBLIC, PUBLIC)
    }

    @Test
    fun disappearingPackageIsUntrusted() {
        doThrow(PackageManager.NameNotFoundException()).whenever(pm).getApplicationInfo(HELPER, 0)
        connect()
        assertThat(flags).containsExactly(PUBLIC)
    }

    @Test
    fun selectorAndTruncatedPsmAreRejectedBeforeNative() {
        for (port in listOf(0x11000, 0x11001, -0xefff)) {
            connect(port)
            connectWithPath(TYPE_L2CAP, port, DATA_PATH_NO_OFFLOAD)
        }
        binder.createSocketChannel(TYPE_L2CAP, "", uuid, 0x11000, INPUT, source)
        binder.createSocketChannelWithOffload(
            TYPE_L2CAP,
            "",
            uuid,
            0x11001,
            INPUT,
            DATA_PATH_NO_OFFLOAD,
            "",
            0,
            0,
            0,
            source,
        )
        assertThat(flags).isEmpty()
    }

    @Test
    fun tapIsLocalToSecureBondedClassicAddress() {
        doReturn(BluetoothDevice.BOND_BONDED).whenever(service).getBondState(device)
        doReturn(BluetoothDevice.CONNECTION_STATE_ENCRYPTED_LE)
            .whenever(service)
            .getConnectionState(device)
        connect(TAP)
        doReturn(BluetoothDevice.CONNECTION_STATE_ENCRYPTED_BREDR)
            .whenever(service)
            .getConnectionState(device)
        doReturn(BluetoothDevice.BOND_NONE).whenever(service).getBondState(device)
        connect(TAP)
        doReturn(BluetoothDevice.BOND_BONDED).whenever(service).getBondState(device)
        doReturn("11:22:33:44:55:67").whenever(service).getBrEdrAddress(device)
        connect(TAP)
        doReturn(device.address).whenever(service).getBrEdrAddress(device)
        binder.connectSocket(device, TYPE_L2CAP, uuid, TAP, 1, source)
        binder.connectSocket(device, TYPE_L2CAP, uuid, TAP, 2, source)
        binder.connectSocket(device, TYPE_LE, uuid, TAP, INPUT, source)
        connectWithPath(TYPE_L2CAP, TAP, DATA_PATH_HARDWARE_OFFLOAD)
        connectWithPath(TYPE_LE, TAP, DATA_PATH_NO_OFFLOAD)
        binder.createSocketChannel(TYPE_L2CAP, "", uuid, -0xefff, INPUT, source)
        assertThat(flags).isEmpty()
        // Native refusal must propagate as a failed connect.
        assertThat(binder.connectSocket(device, TYPE_L2CAP, uuid, TAP, INPUT, source)).isNull()
        assertThat(ports).containsExactly(PSM)
        assertThat(flags).containsExactly(PUBLIC or (1 shl 27))
    }

    @Test
    fun tapRejectsUntrustedCallerEvenWithMatchingAttribution() {
        doReturn(BluetoothDevice.BOND_BONDED).whenever(service).getBondState(device)
        doReturn(BluetoothDevice.CONNECTION_STATE_ENCRYPTED_BREDR)
            .whenever(service)
            .getConnectionState(device)
        doReturn(arrayOf(HELPER, "other")).whenever(pm).getPackagesForUid(caller)
        connect(TAP)
        doReturn(arrayOf(HELPER)).whenever(pm).getPackagesForUid(caller)
        app.uid = caller + 100000
        connect(TAP)
        app.uid = caller
        app.flags = 0
        connect(TAP)
        app.flags = ApplicationInfo.FLAG_SYSTEM
        doReturn(PackageManager.SIGNATURE_NO_MATCH).whenever(pm).checkSignatures("android", HELPER)
        connect(TAP)
        doReturn(PackageManager.SIGNATURE_MATCH).whenever(pm).checkSignatures("android", HELPER)
        doReturn(PackageManager.PERMISSION_DENIED)
            .whenever(service)
            .checkCallingOrSelfPermission(BLUETOOTH_PRIVILEGED)
        connect(TAP)
        assertThat(flags).isEmpty()
    }

    private companion object {
        const val TAP = 0x11000
        const val HELPER = "com.android.bluetooth.bthelper"
        const val PSM = 0x1001
        const val PUBLIC = 3
        const val TRUSTED = PUBLIC or (1 shl 28)
        const val INPUT = PUBLIC or (1 shl 5) or (0xf shl 27)
    }
}
