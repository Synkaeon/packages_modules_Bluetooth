// SPDX-License-Identifier: Apache-2.0

package com.android.bluetooth.btservice

import android.Manifest.permission.BLUETOOTH_CONNECT
import android.Manifest.permission.BLUETOOTH_PRIVILEGED
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothSocket.TYPE_L2CAP
import android.bluetooth.BluetoothSocket.TYPE_LE
import android.bluetooth.BluetoothSocket.TYPE_RFCOMM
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
import com.android.bluetooth.Util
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
    private val destinations = mutableListOf<ByteArray>()
    private val permission = mock<PermissionManager>()

    @Before
    fun setUp() {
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
        doReturn(true).whenever(service).isRfcommSocketOffloadSupported
        val sockets = mock<AdapterNativeInterface>()
        doReturn(sockets).whenever(service).native
        doAnswer {
                flags.add(it.getArgument<Int>(4))
                ports.add(it.getArgument<Int>(3))
                destinations.add(it.getArgument<ByteArray>(2))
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

    private fun bondClassic() {
        doReturn(BluetoothDevice.BOND_BONDED).whenever(service).getBondState(device)
        doReturn(BluetoothDevice.CONNECTION_STATE_ENCRYPTED_BREDR)
            .whenever(service)
            .getConnectionState(device)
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
        bondClassic()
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

    private fun rfcomm(serviceUuid: ParcelUuid, port: Int = -1, input: Int = INPUT) {
        binder.connectSocket(device, TYPE_RFCOMM, serviceUuid, port, input, source)
    }

    private fun rfcommWithPath(serviceUuid: ParcelUuid, path: Int) {
        binder.connectSocketWithOffload(
            device,
            TYPE_RFCOMM,
            serviceUuid,
            -1,
            INPUT,
            path,
            "",
            0,
            0,
            0,
            source,
        )
    }

    @Test
    fun onlyLocalTrackerMapsToControlService() {
        bondClassic()
        rfcomm(TRACKER)
        assertThat(flags).containsExactly(PUBLIC or RFCOMM_TAP)
        assertThat(destinations.single()).isEqualTo(Util.uuidToByteArray(CONTROL))
    }

    @Test
    fun allThreeSoftwareServicesYieldWithoutGrantingTap() {
        for (serviceUuid in listOf(LEGACY, SERIAL, CONTROL)) {
            rfcomm(serviceUuid, input = INPUT xor PUBLIC)
            rfcommWithPath(serviceUuid, DATA_PATH_NO_OFFLOAD)
            assertThat(destinations.last()).isEqualTo(Util.uuidToByteArray(serviceUuid))
        }
        assertThat(flags)
            .containsExactly(
                RFCOMM_YIELD,
                PUBLIC or RFCOMM_YIELD,
                RFCOMM_YIELD,
                PUBLIC or RFCOMM_YIELD,
                RFCOMM_YIELD,
                PUBLIC or RFCOMM_YIELD,
            )
            .inOrder()
    }

    @Test
    fun regularClientsDirectChannelsServersAndOffloadCannotSetPolicy() {
        rfcomm(uuid, port = 7)
        rfcomm(CONTROL, port = 7)
        rfcommWithPath(CONTROL, DATA_PATH_HARDWARE_OFFLOAD)
        binder.createSocketChannel(TYPE_RFCOMM, "", CONTROL, -1, INPUT, source)
        binder.createSocketChannelWithOffload(
            TYPE_RFCOMM,
            "",
            CONTROL,
            -1,
            INPUT,
            DATA_PATH_NO_OFFLOAD,
            "",
            0,
            0,
            0,
            source,
        )
        doReturn(arrayOf("other")).whenever(pm).getPackagesForUid(caller)
        rfcomm(LEGACY)
        rfcomm(SERIAL)
        rfcomm(CONTROL)
        assertThat(flags).containsExactlyElementsIn(List(8) { PUBLIC })
    }

    @Test
    fun localTrackerRequiresSecureBondedSoftwareRfcommWithSdp() {
        bondClassic()
        rfcomm(TRACKER, port = 7)
        rfcomm(TRACKER, input = INPUT or 4)
        rfcomm(TRACKER, input = INPUT xor 1)
        rfcomm(TRACKER, input = INPUT xor 2)
        binder.connectSocket(device, TYPE_LE, TRACKER, -1, INPUT, source)
        rfcommWithPath(TRACKER, DATA_PATH_NO_OFFLOAD)
        rfcommWithPath(TRACKER, DATA_PATH_HARDWARE_OFFLOAD)
        doReturn(BluetoothDevice.BOND_BONDING).whenever(service).getBondState(device)
        rfcomm(TRACKER)
        assertThat(flags).isEmpty()
    }

    @Test
    fun localTrackerRequiresSolePlatformSystemHelperAndBothPermissions() {
        bondClassic()
        doReturn(arrayOf("other")).whenever(pm).getPackagesForUid(caller)
        rfcomm(TRACKER)
        doReturn(arrayOf(HELPER, "other")).whenever(pm).getPackagesForUid(caller)
        rfcomm(TRACKER)
        doReturn(arrayOf(HELPER)).whenever(pm).getPackagesForUid(caller)
        app.uid = caller + 1
        rfcomm(TRACKER)
        app.uid = caller
        app.flags = 0
        rfcomm(TRACKER)
        app.flags = ApplicationInfo.FLAG_SYSTEM
        doReturn(PackageManager.SIGNATURE_NO_MATCH).whenever(pm).checkSignatures("android", HELPER)
        rfcomm(TRACKER)
        doReturn(PackageManager.SIGNATURE_MATCH).whenever(pm).checkSignatures("android", HELPER)
        doReturn(PackageManager.PERMISSION_DENIED)
            .whenever(service)
            .checkCallingOrSelfPermission(BLUETOOTH_PRIVILEGED)
        rfcomm(TRACKER)
        doReturn(PackageManager.PERMISSION_GRANTED)
            .whenever(service)
            .checkCallingOrSelfPermission(BLUETOOTH_PRIVILEGED)
        doReturn(PermissionManager.PERMISSION_SOFT_DENIED)
            .whenever(permission)
            .checkPermissionForPreflight(BLUETOOTH_CONNECT, source)
        rfcomm(TRACKER)
        assertThat(flags).isEmpty()
    }

    @Test
    fun tapAcceptsTheAccessoryUuidUsedByBtHelper() {
        bondClassic()
        val accessory = ParcelUuid.fromString("74ec2172-0bad-4d01-8f77-997b2be0722a")
        binder.connectSocket(device, TYPE_L2CAP, accessory, TAP, INPUT, source)
        assertThat(ports).containsExactly(PSM)
        assertThat(flags).containsExactly(PUBLIC or (1 shl 27))
    }

    @Test
    fun reservedSelectorsCannotCrossTransportsOrUseOffloadOrListen() {
        bondClassic()
        for (serviceUuid in listOf(TRACKER, CONTROL, LEGACY, SERIAL)) {
            binder.connectSocket(device, TYPE_L2CAP, serviceUuid, TAP, INPUT, source)
        }
        binder.connectSocket(device, TYPE_L2CAP, TRACKER, PSM, INPUT, source)
        binder.connectSocket(device, TYPE_LE, TRACKER, PSM, INPUT, source)
        rfcomm(CONTROL, port = TAP)
        connectWithPath(TYPE_RFCOMM, TAP, DATA_PATH_NO_OFFLOAD)
        connectWithPath(TYPE_RFCOMM, TAP, DATA_PATH_HARDWARE_OFFLOAD)
        binder.createSocketChannel(TYPE_RFCOMM, "", TRACKER, -1, INPUT, source)
        binder.createSocketChannel(TYPE_RFCOMM, "", CONTROL, TAP, INPUT, source)
        binder.createSocketChannelWithOffload(
            TYPE_RFCOMM,
            "",
            TRACKER,
            -1,
            INPUT,
            DATA_PATH_HARDWARE_OFFLOAD,
            "",
            0,
            0,
            0,
            source,
        )
        assertThat(flags).isEmpty()
    }

    private companion object {
        val TRACKER = ParcelUuid.fromString("b09d868f-176c-43b2-9510-320f490e91c6")
        val CONTROL = ParcelUuid.fromString("2e73a4ad-332d-41fc-90e2-16bef06523f2")
        val LEGACY = ParcelUuid.fromString("00001102-0000-1000-8000-00805f9b34fd")
        val SERIAL = ParcelUuid.fromString("00001101-0000-1000-8000-00805f9b34fb")
        const val RFCOMM_TAP = 1 shl 29
        const val RFCOMM_YIELD = 1 shl 30
        const val TAP = 0x11000
        const val HELPER = "com.android.bluetooth.bthelper"
        const val PSM = 0x1001
        const val PUBLIC = 3
        const val TRUSTED = PUBLIC or (1 shl 28)
        const val INPUT = PUBLIC or (1 shl 5) or (0xf shl 27)
    }
}
