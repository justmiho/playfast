package com.playfast.android

import com.playfast.android.data.DeviceHistoryLogic
import com.playfast.android.data.SavedDevice
import com.playfast.android.data.ServerAddressParser
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class DeviceHistoryLogicTest {
    private val validFp = "a".repeat(64)

    @Test
    fun enforcesMax32SortedByRecentAndPinsFingerprint() {
        var list = emptyList<SavedDevice>()
        for (i in 1..40) {
            val id = (100000000 + i).toString()
            list = DeviceHistoryLogic.upsertConfirmed(
                existing = list,
                deviceId = id,
                hostName = "PC-$i",
                platform = "windows",
                certFingerprint = validFp,
                encryptedAccessCode = "enc$i",
                nowMs = i.toLong() * 1000L,
            )
        }
        assertEquals(32, list.size)
        assertEquals("100000040", list.first().deviceId)
        assertEquals(validFp, list.first().certFingerprint)

        // PF_ERR_AUTH 后清除配对码但保留设备与钉扎指纹
        list = DeviceHistoryLogic.invalidateCode(list, "100000040")
        assertFalse(list.first().hasSavedCode)
        assertEquals(validFp, list.first().certFingerprint)
    }

    @Test
    fun validatesIdCodeAndBundleServerString() {
        assertTrue(DeviceHistoryLogic.isValidDeviceId("123 456 789"))
        assertFalse(DeviceHistoryLogic.isValidDeviceId("000000000"))
        assertFalse(DeviceHistoryLogic.isValidDeviceId("12345678"))
        assertTrue(DeviceHistoryLogic.isValidAccessCode("Ab12Cd34"))
        assertFalse(DeviceHistoryLogic.isValidAccessCode("Ab12!d34"))

        val (k, a) = ServerAddressParser.splitKeyAndAddress("pfk_${"0".repeat(32)}@relay.example.com:36881")
        assertEquals("pfk_${"0".repeat(32)}", k)
        assertEquals("relay.example.com:36881", a)
        assertTrue(ServerAddressParser.isValidServerKey(k))
        // Matches core/include/playfast/server_key.h: pfk_ suffix allows [0-9A-Za-z] only, never '_'.
        assertFalse(ServerAddressParser.isValidServerKey("pfk_${"0".repeat(31)}_"))
    }

    @Test
    fun preservesLastDirectAddressAcrossRelayAndDirectUpdates() {
        var list = DeviceHistoryLogic.upsertConfirmed(
            existing = emptyList(),
            deviceId = "381651713",
            hostName = "OfficePC",
            platform = "windows",
            certFingerprint = validFp,
            encryptedAccessCode = "enc1",
            nowMs = 1000L,
            directAddress = "10.0.2.2:36880",
        )
        assertEquals("10.0.2.2:36880", list.first().lastDirectAddress)

        list = DeviceHistoryLogic.upsertConfirmed(
            existing = list,
            deviceId = "381651713",
            hostName = "OfficePC",
            platform = "windows",
            certFingerprint = validFp,
            encryptedAccessCode = "enc2",
            nowMs = 2000L,
            directAddress = "",
        )
        assertEquals("10.0.2.2:36880", list.first().lastDirectAddress)
    }
}
