package com.playfast.android

import com.playfast.android.agent.AgentProtocolReducer
import com.playfast.android.agent.AgentSideEffect
import com.playfast.android.data.AgentSettings
import com.playfast.android.data.AgentSettingsLogic
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class AgentProtocolTest {
    @Test
    fun hostStatusAndLiveToggleHydrateFullConfigAndDriveMic() {
        val settings = AgentSettings(
            dialect = AgentSettingsLogic.DIALECT_HTTP_VLM,
            url = "https://api.example.com/v1",
            model = "vision-pro",
            encryptedApiKey = "enc_placeholder",
            asrMode = AgentSettingsLogic.ASR_MODE_HTTP,
            asrProfile = "sensevoice-small",
            asrEndpoint = "https://asr.example.com/v1",
            asrModel = "whisper-1",
            encryptedAsrApiKey = "enc_asr",
            captureMaxEdge = 1600,
            captureJpegQuality = 72,
            deviceTarget = "windows",
            displayTarget = "2",
            virtualCursor = true,
            routeRepliesToCaptions = true,
            ttsEnabled = true,
        )
        val reducer = AgentProtocolReducer(
            configProvider = {
                AgentSettingsLogic.buildRemoteConfigPayload(settings, "sk-test", "asr-test", includeSecrets = true) to
                    settings.deviceTarget
            },
        )
        reducer.updateSettingsMeta(
            isConfigured = settings.isConfigured,
            virtualCursor = settings.virtualCursor,
            routeRepliesToCaptions = settings.routeRepliesToCaptions,
            ttsEnabled = settings.ttsEnabled,
            displayTarget = settings.displayTarget,
        )
        assertFalse(reducer.state.hostAvailable)

        val statusFx = reducer.onTunnelMessage(5, """{"available":true}""", nowMs = 1000L)
        assertTrue(reducer.state.hostAvailable)
        val cfgRpc = statusFx.filterIsInstance<AgentSideEffect.SendTunnel>()
            .map { JSONObject(it.json) }
            .first { it.optString("path") == "/v1/config" }
        val body = cfgRpc.getJSONObject("body")
        assertEquals("deepseek", body.getString("dialect"))
        assertEquals("https://api.example.com/v1", body.getString("url"))
        assertEquals("sk-test", body.getString("token"))
        assertEquals("asr-test", body.getJSONObject("asr").getString("api_key"))
        assertTrue(body.getJSONObject("tts").getBoolean("enabled"))
        assertEquals("2", body.getString("display_target"))

        assertTrue(
            statusFx.any {
                it is AgentSideEffect.SendTunnel && it.kind == 3 &&
                    JSONObject(it.json).optString("path") == "/v1/device"
            },
        )
        assertTrue(
            statusFx.any {
                it is AgentSideEffect.SendTunnel && it.kind == 3 &&
                    JSONObject(it.json).optString("path") == "/v1/displays"
            },
        )

        val liveFx = reducer.setLive(true, nowMs = 1100L)
        assertTrue(reducer.state.liveOn)
        assertTrue(liveFx.any { it is AgentSideEffect.SetMicActive && it.on })
        assertTrue(
            liveFx.any {
                it is AgentSideEffect.SendTunnel && it.kind == 1 && JSONObject(it.json).optString("type") == "live.start"
            },
        )

        val stopFx = reducer.stopTask(pauseLive = true)
        assertFalse(reducer.state.liveOn)
        assertTrue(stopFx.any { it is AgentSideEffect.SetMicActive && !it.on })
        assertTrue(
            stopFx.any {
                it is AgentSideEffect.SendTunnel && it.kind == 1 &&
                    JSONObject(it.json).optString("type") == "computer.input.nack" &&
                    JSONObject(it.json).optJSONObject("data")?.optString("scope") == "escape"
            },
        )
    }

    @Test
    fun unconfiguredOrOfflineHostWarnsInsteadOfSending() {
        val reducer = AgentProtocolReducer()
        val offlineFx = reducer.setLive(true, nowMs = 100L)
        assertTrue(offlineFx.isEmpty())
        assertEquals("warning", reducer.state.captionRole)
        assertTrue(reducer.state.captionText.contains("AI Core"))

        reducer.onTunnelMessage(5, """{"available":true}""", nowMs = 200L)
        val uncfgLiveFx = reducer.setLive(true, nowMs = 300L)
        assertTrue(uncfgLiveFx.isEmpty())
        assertFalse(reducer.state.liveOn)
        assertEquals("warning", reducer.state.captionRole)
        assertTrue(reducer.state.captionText.contains("配置 AI"))

        val uncfgTextFx = reducer.sendText("打开记事本", nowMs = 400L)
        assertTrue(uncfgTextFx.isEmpty())
    }

    @Test
    fun rpcErrorResponseUpdatesNoticeAndShowsWarning() {
        val reducer = AgentProtocolReducer()
        reducer.updateSettingsMeta(
            isConfigured = true,
            virtualCursor = true,
            routeRepliesToCaptions = true,
            ttsEnabled = false,
            displayTarget = "auto",
        )
        reducer.onTunnelMessage(5, """{"available":true}""", nowMs = 100L)
        val syncFx = reducer.syncUpdatedConfig(nowMs = 200L)
        assertTrue(reducer.state.savingConfig)
        val cfgId = syncFx.filterIsInstance<AgentSideEffect.SendTunnel>()
            .map { JSONObject(it.json) }
            .first { it.optString("path") == "/v1/config" }
            .getInt("id")

        reducer.onTunnelMessage(
            4,
            """{"id":$cfgId,"status":401,"body":{"error":"invalid api key"}}""",
            nowMs = 300L,
        )
        assertFalse(reducer.state.savingConfig)
        assertFalse(reducer.state.saveNoticeOk)
        assertTrue(reducer.state.saveNotice.contains("invalid api key"))
        assertEquals("warning", reducer.state.captionRole)
        assertTrue(reducer.state.captionText.contains("401"))
    }

    @Test
    fun micErrorRollsBackLiveAndTtsStateEmitsWsEvent() {
        val reducer = AgentProtocolReducer()
        reducer.updateSettingsMeta(
            isConfigured = true,
            virtualCursor = true,
            routeRepliesToCaptions = true,
            ttsEnabled = true,
            displayTarget = "auto",
        )
        reducer.onTunnelMessage(5, """{"available":true}""", nowMs = 100L)
        reducer.setLive(true, nowMs = 200L)
        assertTrue(reducer.state.liveOn)

        val errFx = reducer.onMicError(nowMs = 300L)
        assertFalse(reducer.state.liveOn)
        assertTrue(errFx.any { it is AgentSideEffect.SetMicActive && !it.on })
        assertTrue(errFx.any { it is AgentSideEffect.SendTunnel && JSONObject(it.json).optString("type") == "live.stop" })
        assertEquals("warning", reducer.state.captionRole)
        assertTrue(reducer.state.captionText.contains("麦克风"))

        val ttsFx = reducer.onTtsSpeakingChanged(true)
        assertTrue(
            ttsFx.any {
                it is AgentSideEffect.SendTunnel &&
                    JSONObject(it.json).optString("type") == "tts.state" &&
                    JSONObject(it.json).optJSONObject("data")?.optBoolean("speaking") == true
            },
        )
    }

    @Test
    fun tasksClearAndRerunAndToolbarToggleWork() {
        val reducer = AgentProtocolReducer()
        reducer.updateSettingsMeta(
            isConfigured = true,
            virtualCursor = true,
            routeRepliesToCaptions = false,
            ttsEnabled = false,
            displayTarget = "auto",
        )
        reducer.onTunnelMessage(5, """{"available":true}""", nowMs = 100L)
        reducer.onTunnelMessage(
            1,
            """{"type":"task.updated","data":{"task_id":"1","title":"打开微信","state":"done"}}""",
            nowMs = 200L,
        )
        reducer.onTunnelMessage(
            1,
            """{"type":"task.updated","data":{"task_id":"2","title":"整理下载目录","state":"active"}}""",
            nowMs = 210L,
        )
        assertEquals(2, reducer.state.tasks.size)
        val rerunFx = reducer.rerunTask("打开微信", nowMs = 220L)
        assertTrue(
            rerunFx.any {
                it is AgentSideEffect.SendTunnel && JSONObject(it.json).optString("type") == "input.text.append"
            },
        )
        reducer.clearCompletedTasks()
        assertEquals(1, reducer.state.tasks.size)
        assertEquals("2", reducer.state.tasks.first().taskId)

        reducer.onToolbarAiClicked()
        assertTrue(reducer.state.barExpanded)
        reducer.onToolbarAiClicked()
        assertFalse(reducer.state.barExpanded)

        reducer.onTunnelMessage(
            1,
            """{"type":"goal.updated","data":{"text":"检查渲染队列","state":"running","round":3}}""",
            nowMs = 240L,
        )
        assertEquals("检查渲染队列", reducer.state.goalText)
        assertEquals("running", reducer.state.goalState)
        assertEquals(3, reducer.state.goalRound)
        reducer.clearGoal()
        assertEquals(0, reducer.state.goalRound)
    }

    @Test
    fun inkDrawNormalizesPixelCoordsAndExpiresCleanly() {
        val reducer = AgentProtocolReducer()
        reducer.onTunnelMessage(5, """{"available":true}""", nowMs = 0L)
        val inkJson = """
            {
              "type": "ink.draw",
              "data": {
                "shape": "stroke",
                "color": "emerald",
                "width": 5,
                "frame_width": 1000,
                "frame_height": 500,
                "points": [[250, 250], [750, 500]],
                "ttl_ms": 2000
              }
            }
        """.trimIndent()
        reducer.onTunnelMessage(1, inkJson, nowMs = 1000L)
        assertEquals(1, reducer.state.inkItems.size)
        val item = reducer.state.inkItems.first()
        assertEquals("#10B981", item.colorHex)
        assertEquals(0.25f, item.points[0].x, 0.001f)
        assertEquals(0.50f, item.points[0].y, 0.001f)
        assertEquals(0.75f, item.points[1].x, 0.001f)
        assertEquals(1.00f, item.points[1].y, 0.001f)

        reducer.tickExpiry(nowMs = 3100L)
        assertTrue(reducer.state.inkItems.isEmpty())
    }

    @Test
    fun agentSettingsLogicCleansFieldsAndBuildsExactPayload() {
        assertEquals(
            "https://api.openai.com/v1",
            AgentSettingsLogic.cleanAsciiField(" https：／/api.openai.com／v1 "),
        )
        assertEquals("sk-test-123", AgentSettingsLogic.cleanAsciiField("sk–test—123\u200B"))

        val (oaUrl, oaModel) = AgentSettingsLogic.selectDialectPresets("", "", AgentSettingsLogic.DIALECT_OPENAI_REALTIME)
        assertEquals("wss://api.openai.com/v1/realtime", oaUrl)
        assertEquals("gpt-4o-realtime-preview", oaModel)

        val (customKeptUrl, customKeptModel) = AgentSettingsLogic.selectDialectPresets(
            "https://my-proxy.local/v1",
            "custom-vlm",
            AgentSettingsLogic.DIALECT_GEMINI_LIVE,
        )
        assertEquals("https://my-proxy.local/v1", customKeptUrl)
        assertEquals("custom-vlm", customKeptModel)

        val clamped = AgentSettings(
            dialect = AgentSettingsLogic.DIALECT_GEMINI_LIVE,
            captureMaxEdge = 100,
            captureJpegQuality = 999,
            displayTarget = "",
        )
        val payload = AgentSettingsLogic.buildRemoteConfigPayload(clamped, "gm-key", "", includeSecrets = true)
        assertEquals("gemini_live", payload.getString("dialect"))
        assertEquals("gm-key", payload.getString("token"))
        assertEquals(640, payload.getJSONObject("capture").getInt("max_edge"))
        assertEquals(95, payload.getJSONObject("capture").getInt("jpeg_quality"))
        assertEquals("auto", payload.getString("display_target"))
        assertEquals("local", payload.getJSONObject("asr").getString("mode"))
        assertEquals("sensevoice-small", payload.getJSONObject("asr").getString("local_profile"))
        val pfExt = payload.getJSONObject("playfast")
        assertEquals(160, pfExt.getInt("max_steps_per_task"))
        assertEquals(30, pfExt.getInt("click_hover_ms"))
        assertEquals(45, pfExt.getInt("click_hold_ms"))
        assertFalse(pfExt.getBoolean("remote_esc_stop"))
    }

    @Test
    fun pushToTalkStopsLiveDrainsMicBeforeAudioEndAndSupportsCancel() {
        val reducer = AgentProtocolReducer()
        reducer.updateSettingsMeta(
            isConfigured = true,
            virtualCursor = true,
            routeRepliesToCaptions = true,
            ttsEnabled = false,
            displayTarget = "auto",
        )
        reducer.onTunnelMessage(5, """{"available":true}""", nowMs = 100L)
        reducer.setLive(true, nowMs = 150L)
        assertTrue(reducer.state.liveOn)

        val startFx = reducer.startPushToTalk(nowMs = 200L)
        assertFalse(reducer.state.liveOn)
        assertTrue(reducer.state.pttRecording)
        assertTrue(
            startFx.any {
                it is AgentSideEffect.SendTunnel &&
                    JSONObject(it.json).optString("type") == "live.stop"
            },
        )
        assertTrue(startFx.any { it is AgentSideEffect.SetMicActive && it.on })

        val finishFx = reducer.finishPushToTalk(nowMs = 1200L, cancelled = false)
        assertFalse(reducer.state.pttRecording)
        assertTrue(reducer.state.awaitingVoiceAsr)
        assertEquals("Hearing", reducer.state.statusLabel)
        assertEquals("", reducer.state.captionText)
        assertTrue(reducer.state.busy)
        val micOffIdx = finishFx.indexOfFirst { it is AgentSideEffect.SetMicActive && !it.on }
        val audioEndIdx = finishFx.indexOfFirst {
            it is AgentSideEffect.SendTunnel && JSONObject(it.json).optString("type") == "input.audio.end"
        }
        assertTrue(micOffIdx >= 0)
        assertTrue(audioEndIdx > micOffIdx)

        reducer.startPushToTalk(nowMs = 2000L)
        assertTrue(reducer.state.pttRecording)
        val cancelFx = reducer.finishPushToTalk(nowMs = 2400L, cancelled = true)
        assertFalse(reducer.state.pttRecording)
        assertFalse(reducer.state.awaitingVoiceAsr)
        assertTrue(cancelFx.any { it is AgentSideEffect.SetMicActive && !it.on })
        assertFalse(
            cancelFx.any {
                it is AgentSideEffect.SendTunnel && JSONObject(it.json).optString("type") == "input.audio.end"
            },
        )
        assertTrue(
            cancelFx.any {
                it is AgentSideEffect.SendTunnel && JSONObject(it.json).optString("type") == "live.stop"
            },
        )
    }

    @Test
    fun stopTaskImmediatelyClearsBusyWithoutHostReply() {
        val reducer = AgentProtocolReducer()
        reducer.updateSettingsMeta(
            isConfigured = true,
            virtualCursor = true,
            routeRepliesToCaptions = true,
            ttsEnabled = false,
            displayTarget = "auto",
        )
        reducer.onTunnelMessage(5, """{"available":true}""", nowMs = 100L)
        reducer.startPushToTalk(nowMs = 200L)
        reducer.finishPushToTalk(nowMs = 800L, cancelled = false)
        assertTrue(reducer.state.busy)

        val stopFx = reducer.stopTask(pauseLive = false, nowMs = 900L)
        assertFalse(reducer.state.busy)
        assertFalse(reducer.state.awaitingVoiceAsr)
        assertEquals("Paused", reducer.state.statusLabel)
        assertEquals("", reducer.state.captionText)
        assertTrue(stopFx.any { it is AgentSideEffect.StopTts })
        assertTrue(
            stopFx.any {
                it is AgentSideEffect.SendTunnel && JSONObject(it.json).optString("type") == "computer.input.nack"
            },
        )

        // Active task should also transition to stopped locally even without remote ack.
        reducer.onTunnelMessage(
            1,
            """{"type":"task.updated","data":{"task_id":"42","title":"打开记事本","state":"active"}}""",
            nowMs = 1000L,
        )
        assertTrue(reducer.state.busy)
        reducer.stopTask(pauseLive = false, nowMs = 1100L)
        assertFalse(reducer.state.busy)
        assertEquals("stopped", reducer.state.tasks.first { it.taskId == "42" }.state)
        assertEquals("", reducer.state.captionText)
    }

    @Test
    fun silenceTimeoutAndEmptyIdleLabelExitVoiceWaitingState() {
        val reducer = AgentProtocolReducer()
        reducer.updateSettingsMeta(
            isConfigured = true,
            virtualCursor = true,
            routeRepliesToCaptions = true,
            ttsEnabled = false,
            displayTarget = "auto",
        )
        reducer.onTunnelMessage(5, """{"available":true}""", nowMs = 100L)

        // 1) Silence detection clears busy, sends live.stop, and warns.
        reducer.startPushToTalk(nowMs = 200L)
        reducer.finishPushToTalk(nowMs = 700L, cancelled = false)
        val silenceFx = reducer.onMicSilenceDetected(nowMs = 710L)
        assertFalse(reducer.state.busy)
        assertFalse(reducer.state.awaitingVoiceAsr)
        assertEquals("warning", reducer.state.captionRole)
        assertTrue(reducer.state.captionText.contains("静音"))
        assertTrue(
            silenceFx.any {
                it is AgentSideEffect.SendTunnel && JSONObject(it.json).optString("type") == "live.stop"
            },
        )

        // 2) 15s ASR timeout clears busy and warns.
        reducer.startPushToTalk(nowMs = 1000L)
        reducer.finishPushToTalk(nowMs = 1500L, cancelled = false)
        reducer.tickExpiry(nowMs = 16000L)
        assertTrue(reducer.state.awaitingVoiceAsr)
        reducer.tickExpiry(nowMs = 16500L)
        assertFalse(reducer.state.busy)
        assertFalse(reducer.state.awaitingVoiceAsr)
        assertEquals("warning", reducer.state.captionRole)
        assertTrue(reducer.state.captionText.contains("超时"))

        // 3) Remote Idle label during awaitingVoiceAsr clears busy and warns.
        reducer.startPushToTalk(nowMs = 20000L)
        reducer.finishPushToTalk(nowMs = 20500L, cancelled = false)
        reducer.onTunnelMessage(1, """{"type":"computer.label.updated","data":{"label":"Idle"}}""", nowMs = 21000L)
        assertFalse(reducer.state.busy)
        assertFalse(reducer.state.awaitingVoiceAsr)
        assertEquals("warning", reducer.state.captionRole)
        assertTrue(reducer.state.captionText.contains("未识别到有效语音指令"))
    }

    @Test
    fun sendTextWatchdogClearsStuckThinkingWhenHostUnresponsiveAndDisarmsOnTaskUpdate() {
        val reducer = AgentProtocolReducer()
        reducer.updateSettingsMeta(
            isConfigured = true,
            virtualCursor = true,
            routeRepliesToCaptions = true,
            ttsEnabled = false,
            displayTarget = "auto",
        )
        reducer.onTunnelMessage(5, """{"available":true}""", nowMs = 100L)

        // 1) No remote reply -> watchdog expires after 12s, clears busy, shows warning.
        reducer.sendText("帮我打开浏览器", nowMs = 1000L)
        assertTrue(reducer.state.busy)
        assertEquals("帮我打开浏览器", reducer.state.captionText)
        assertEquals("user", reducer.state.captionRole)
        assertEquals(13000L, reducer.state.pendingCommandDeadlineMs)
        // Cold-start Paused label before session.created must not flicker busy off.
        reducer.onTunnelMessage(1, """{"type":"computer.label.updated","data":{"label":"Paused"}}""", nowMs = 1200L)
        assertTrue(reducer.state.busy)
        reducer.tickExpiry(nowMs = 12999L)
        assertTrue(reducer.state.busy)
        reducer.tickExpiry(nowMs = 13000L)
        assertFalse(reducer.state.busy)
        assertEquals(0L, reducer.state.pendingCommandDeadlineMs)
        assertEquals("warning", reducer.state.captionRole)
        assertTrue(reducer.state.captionText.contains("未响应"))

        // 2) Receiving task.updated(active) disarms the 12s watchdog so long tasks keep running.
        reducer.sendText("整理桌面文件", nowMs = 20000L)
        assertTrue(reducer.state.pendingCommandDeadlineMs > 0L)
        reducer.onTunnelMessage(
            1,
            """{"type":"task.updated","data":{"task_id":"9","title":"整理桌面文件","state":"active"}}""",
            nowMs = 21000L,
        )
        assertEquals(0L, reducer.state.pendingCommandDeadlineMs)
        reducer.tickExpiry(nowMs = 60000L)
        assertTrue(reducer.state.busy)
        assertFalse(reducer.state.replyWarning)

        reducer.onTunnelMessage(
            1,
            """{"type":"task.updated","data":{"task_id":"9","title":"整理桌面文件","state":"done"}}""",
            nowMs = 65000L,
        )
        reducer.onTunnelMessage(1, """{"type":"computer.label.updated","data":{"label":"Idle"}}""", nowMs = 65100L)
        assertFalse(reducer.state.busy)
    }

    @Test
    fun sanitizeModelDisplayTextStripsInlineDsmlArtifacts() {
        val reducer = AgentProtocolReducer()
        reducer.updateSettingsMeta(
            isConfigured = true,
            virtualCursor = true,
            routeRepliesToCaptions = true,
            ttsEnabled = true,
            displayTarget = "auto",
        )
        reducer.onTunnelMessage(5, """{"available":true}""", nowMs = 100L)

        // Direct pure-helper assertions.
        assertEquals(
            "我啥都能干点儿",
            AgentProtocolReducer.sanitizeModelDisplayText("""string="true">我啥都能干点儿"""),
        )
        assertEquals(
            "你好",
            AgentProtocolReducer.sanitizeModelDisplayText("""name="text" string="false">你好"""),
        )
        assertEquals(
            "测试文本",
            AgentProtocolReducer.sanitizeModelDisplayText("""<｜DSML｜calls>string="true">测试文本</｜DSML｜calls>"""),
        )
        assertEquals(
            "普通回复不受影响（a > b 且含 string=1）",
            AgentProtocolReducer.sanitizeModelDisplayText("普通回复不受影响（a > b 且含 string=1）"),
        )

        // Verify say / tts.speak / ink.draw(caption) paths strip prefixes.
        val sayFx = reducer.onTunnelMessage(
            1,
            """{"type":"say","data":{"text":"string=\"true\">我啥都能干点儿"}}""",
            nowMs = 200L,
        )
        assertTrue(sayFx.isEmpty())
        assertEquals("我啥都能干点儿", reducer.state.captionText)

        val ttsFx = reducer.onTunnelMessage(
            1,
            """{"type":"tts.speak","data":{"text":"name=\"text\" string=\"false\">语音播报内容","rate":1.0}}""",
            nowMs = 300L,
        )
        val speak = ttsFx.filterIsInstance<AgentSideEffect.SpeakTts>().single()
        assertEquals("语音播报内容", speak.text)

        reducer.onTunnelMessage(
            1,
            """{"type":"ink.draw","data":{"shape":"caption","text":"<｜DSML｜invoke name=\"caption\">string=\"true\">标注字幕</｜DSML｜invoke>","ttl_ms":4000}}""",
            nowMs = 400L,
        )
        assertEquals("标注字幕", reducer.state.captionText)
        assertEquals("ai", reducer.state.captionRole)
    }

    @Test
    fun roleMetadataAndSeqTrackUserAiAndWarningCaptions() {
        val reducer = AgentProtocolReducer()
        reducer.updateSettingsMeta(
            isConfigured = true,
            virtualCursor = true,
            routeRepliesToCaptions = true,
            ttsEnabled = false,
            displayTarget = "auto",
        )
        reducer.onTunnelMessage(5, """{"available":true}""", nowMs = 100L)

        reducer.sendText("帮我查天气", nowMs = 200L)
        assertEquals("user", reducer.state.captionRole)
        assertEquals("帮我查天气", reducer.state.captionText)
        val seq1 = reducer.state.captionSeq
        assertTrue(seq1 > 0)

        reducer.onTunnelMessage(1, """{"type":"live.transcript","data":{"text":"打开设置"}}""", nowMs = 300L)
        assertEquals("user", reducer.state.captionRole)
        assertEquals("打开设置", reducer.state.captionText)
        assertEquals(seq1 + 1, reducer.state.captionSeq)

        reducer.onTunnelMessage(1, """{"type":"say","data":{"text":"好的，正在打开"}}""", nowMs = 400L)
        assertEquals("ai", reducer.state.captionRole)
        assertEquals("好的，正在打开", reducer.state.captionText)
        assertEquals(seq1 + 2, reducer.state.captionSeq)

        reducer.onTunnelMessage(1, """{"type":"error","data":{"code":"runtime","message":"模型超时"}}""", nowMs = 500L)
        assertEquals("warning", reducer.state.captionRole)
        assertEquals("模型超时", reducer.state.captionText)
        assertEquals(seq1 + 3, reducer.state.captionSeq)
    }

    @Test
    fun goalModeLifecyclePauseResumeClearAndReconnectSync() {
        val reducer = AgentProtocolReducer()
        reducer.updateSettingsMeta(
            isConfigured = true,
            virtualCursor = true,
            routeRepliesToCaptions = true,
            ttsEnabled = false,
            displayTarget = "auto",
        )
        reducer.onTunnelMessage(5, """{"available":true}""", nowMs = 100L)

        val setFx = reducer.setGoal("打完这一局云顶", startNow = true, nowMs = 200L)
        assertTrue(reducer.state.hasGoal)
        assertTrue(reducer.state.goalRunning)
        assertTrue(reducer.state.busy)
        val setMsg = setFx.filterIsInstance<AgentSideEffect.SendTunnel>()
            .map { JSONObject(it.json) }
            .first { it.optString("type") == "goal.set" }
        assertEquals("打完这一局云顶", setMsg.getJSONObject("data").getString("text"))
        assertTrue(setMsg.getJSONObject("data").getBoolean("active"))

        // max_steps warning is suppressed while goalRunning is true.
        reducer.onTunnelMessage(1, """{"type":"task.outcome","data":{"outcome":"max_steps"}}""", nowMs = 250L)
        assertEquals("", reducer.state.captionText)

        // goal.updated blocked pauses and displays warning reason.
        reducer.onTunnelMessage(
            1,
            """{"type":"goal.updated","data":{"text":"打完这一局云顶","state":"paused","blocked":true,"reason":"请先扫码登录"}}""",
            nowMs = 300L,
        )
        assertEquals("paused", reducer.state.goalState)
        assertFalse(reducer.state.goalRunning)
        assertEquals("warning", reducer.state.captionRole)
        assertEquals("请先扫码登录", reducer.state.captionText)

        // resumeGoal sends goal.resume and marks running.
        val resumeFx = reducer.resumeGoal(nowMs = 400L)
        assertTrue(reducer.state.goalRunning)
        assertTrue(resumeFx.any { it is AgentSideEffect.SendTunnel && JSONObject(it.json).optString("type") == "goal.resume" })

        // stopTask automatically pauses active goal.
        reducer.stopTask(pauseLive = false, nowMs = 450L)
        assertEquals("paused", reducer.state.goalState)
        assertFalse(reducer.state.goalRunning)

        // pauseGoal after resume sends goal.pause.
        reducer.toggleGoalRunning(nowMs = 500L)
        assertTrue(reducer.state.goalRunning)
        val pauseFx = reducer.toggleGoalRunning(nowMs = 550L)
        assertEquals("paused", reducer.state.goalState)
        assertTrue(pauseFx.any { it is AgentSideEffect.SendTunnel && JSONObject(it.json).optString("type") == "goal.pause" })

        // session.created re-syncs existing goal to host.
        val reconnectFx = reducer.onTunnelMessage(
            1,
            """{"type":"session.created","data":{"session":"s_new"}}""",
            nowMs = 600L,
        )
        val resyncMsg = reconnectFx.filterIsInstance<AgentSideEffect.SendTunnel>()
            .map { JSONObject(it.json) }
            .first { it.optString("type") == "goal.set" }
        assertEquals("打完这一局云顶", resyncMsg.getJSONObject("data").getString("text"))
        assertFalse(resyncMsg.getJSONObject("data").getBoolean("active"))

        // done and cleared transitions.
        reducer.onTunnelMessage(1, """{"type":"goal.updated","data":{"text":"打完这一局云顶","state":"done"}}""", nowMs = 700L)
        assertEquals("done", reducer.state.goalState)
        assertTrue(reducer.state.hasGoal)

        val clearFx = reducer.clearGoal()
        assertFalse(reducer.state.hasGoal)
        assertEquals("", reducer.state.goalState)
        assertTrue(clearFx.any { it is AgentSideEffect.SendTunnel && JSONObject(it.json).optString("type") == "goal.clear" })
    }

    @Test
    fun taskCompletionDuringPlanningImmediatelyClearsThinkingRingAndBusyEvenWithoutIdleLabel() {
        val reducer = AgentProtocolReducer()
        reducer.updateSettingsMeta(
            isConfigured = true,
            virtualCursor = true,
            routeRepliesToCaptions = true,
            ttsEnabled = false,
            displayTarget = "auto",
        )
        reducer.onTunnelMessage(5, """{"available":true}""", nowMs = 100L)
        reducer.sendText("打开wegame", nowMs = 200L)
        assertTrue(reducer.state.busy)
        reducer.onTunnelMessage(
            1,
            """{"type":"session.created","data":{"session":"s_1"}}""",
            nowMs = 220L,
        )
        reducer.onTunnelMessage(
            1,
            """{"type":"task.updated","data":{"task_id":"15","title":"打开wegame","state":"active"}}""",
            nowMs = 240L,
        )
        reducer.onTunnelMessage(
            1,
            """{"type":"computer.label.updated","data":{"label":"Working","detail":"Planning"}}""",
            nowMs = 260L,
        )
        assertEquals("Planning", reducer.state.statusDetail)
        assertTrue(reducer.state.busy)

        reducer.onTunnelMessage(
            1,
            """{"type":"say","data":{"text":"WeGame 已打开，界面已经显示在前台。"}}""",
            nowMs = 280L,
        )
        assertTrue(reducer.state.busy)

        // Even without a trailing computer.label.updated("Idle"), task.updated(done) must settle status immediately.
        reducer.onTunnelMessage(
            1,
            """{"type":"task.updated","data":{"task_id":"15","title":"打开wegame","state":"done"}}""",
            nowMs = 300L,
        )
        assertFalse(reducer.state.busy)
        assertEquals("Paused", reducer.state.statusLabel)
        assertEquals("", reducer.state.statusDetail)
    }

    @Test
    fun taskOutcomeAndPreSessionTaskKeyMismatchNeverLeaveOrphanedActiveTask() {
        val reducer = AgentProtocolReducer()
        reducer.updateSettingsMeta(
            isConfigured = true,
            virtualCursor = true,
            routeRepliesToCaptions = true,
            ttsEnabled = false,
            displayTarget = "auto",
        )
        reducer.onTunnelMessage(5, """{"available":true}""", nowMs = 100L)

        // 1) Task created before session.created gets updated in-place after session.created without orphaned active row.
        reducer.onTunnelMessage(
            1,
            """{"type":"task.updated","data":{"task_id":"1","title":"预会话任务","state":"active"}}""",
            nowMs = 120L,
        )
        assertTrue(reducer.state.busy)
        reducer.onTunnelMessage(
            1,
            """{"type":"session.created","data":{"session":"s_9"}}""",
            nowMs = 140L,
        )
        reducer.onTunnelMessage(
            1,
            """{"type":"task.updated","data":{"task_id":"1","title":"预会话任务","state":"done"}}""",
            nowMs = 160L,
        )
        assertEquals(1, reducer.state.tasks.size)
        assertEquals("s_9/1", reducer.state.tasks.single().key)
        assertEquals("done", reducer.state.tasks.single().state)
        assertFalse(reducer.state.busy)
        assertEquals("Paused", reducer.state.statusLabel)
        assertEquals("", reducer.state.statusDetail)

        // 2) task.outcome alone during Working/Planning closes the active task and clears busy + statusDetail.
        reducer.onTunnelMessage(
            1,
            """{"type":"task.updated","data":{"task_id":"2","title":"打开浏览器","state":"active"}}""",
            nowMs = 200L,
        )
        reducer.onTunnelMessage(
            1,
            """{"type":"computer.label.updated","data":{"label":"Working","detail":"Planning"}}""",
            nowMs = 220L,
        )
        assertTrue(reducer.state.busy)
        reducer.onTunnelMessage(
            1,
            """{"type":"task.outcome","data":{"task_id":"2","outcome":"completed"}}""",
            nowMs = 240L,
        )
        assertEquals("done", reducer.state.tasks.first { it.taskId == "2" }.state)
        assertFalse(reducer.state.busy)
        assertEquals("Paused", reducer.state.statusLabel)
        assertEquals("", reducer.state.statusDetail)

        // 3) goal.updated transitioning to paused / done / cleared settles statusDetail and busy when no active task remains.
        reducer.onTunnelMessage(
            1,
            """{"type":"goal.updated","data":{"text":"持续监控","state":"running"}}""",
            nowMs = 300L,
        )
        reducer.onTunnelMessage(
            1,
            """{"type":"computer.label.updated","data":{"label":"Working","detail":"Planning"}}""",
            nowMs = 310L,
        )
        assertTrue(reducer.state.busy)
        reducer.onTunnelMessage(
            1,
            """{"type":"goal.updated","data":{"text":"持续监控","state":"paused"}}""",
            nowMs = 320L,
        )
        assertFalse(reducer.state.busy)
        assertEquals("Paused", reducer.state.statusLabel)
        assertEquals("", reducer.state.statusDetail)

        reducer.onTunnelMessage(
            1,
            """{"type":"computer.label.updated","data":{"label":"Working","detail":"Planning"}}""",
            nowMs = 340L,
        )
        reducer.onTunnelMessage(
            1,
            """{"type":"goal.updated","data":{"text":"持续监控","state":"done"}}""",
            nowMs = 350L,
        )
        assertFalse(reducer.state.busy)
        assertEquals("", reducer.state.statusDetail)

        reducer.onTunnelMessage(
            1,
            """{"type":"computer.label.updated","data":{"label":"Working","detail":"Planning"}}""",
            nowMs = 370L,
        )
        reducer.onTunnelMessage(
            1,
            """{"type":"goal.updated","data":{"text":"","state":"cleared"}}""",
            nowMs = 380L,
        )
        assertFalse(reducer.state.busy)
        assertEquals("", reducer.state.statusDetail)
    }

    @Test
    fun multiChannelModelPoolDualBrainAndPlaybookLifecycleMatchSharedCore() {
        // 1. Legacy single-model settings seamlessly migrate into default channel #1
        val legacy = AgentSettings(
            dialect = AgentSettingsLogic.DIALECT_HTTP_VLM,
            url = "https://api.deepseek.com/v1",
            model = "deepseek-vl-fast",
            encryptedApiKey = "ENC_LEGACY_BLOB",
        )
        val migrated = AgentSettingsLogic.normalizeAndResolve(legacy)
        assertEquals(1, migrated.settings.channels.size)
        assertEquals("ch_default", migrated.settings.fastProviderId)
        assertEquals("deepseek-vl-fast", migrated.settings.fastModel)
        assertEquals("ENC_LEGACY_BLOB", migrated.fastEncryptedApiKey)

        // 2. Cross-channel Fast + Slow Brain resolution & Realtime auto-collapse
        val chFast = com.playfast.android.data.AgentProviderChannelItem(
            id = "ch_fast",
            name = "本机 vLLM",
            dialect = AgentSettingsLogic.DIALECT_HTTP_VLM,
            baseUrl = "http://127.0.0.1:8000/v1",
            models = listOf("qwen2.5-vl-7b"),
            encryptedApiKey = "ENC_FAST",
        )
        val chSlow = com.playfast.android.data.AgentProviderChannelItem(
            id = "ch_slow",
            name = "OpenRouter",
            dialect = AgentSettingsLogic.DIALECT_HTTP_VLM,
            baseUrl = "https://openrouter.ai/api/v1",
            models = listOf("anthropic/claude-sonnet-4"),
            encryptedApiKey = "ENC_SLOW",
        )
        val chLive = com.playfast.android.data.AgentProviderChannelItem(
            id = "ch_live",
            name = "Gemini Live",
            dialect = AgentSettingsLogic.DIALECT_GEMINI_LIVE,
            models = listOf("gemini-2.0-flash-live-001"),
            encryptedApiKey = "ENC_LIVE",
        )

        val dualCfg = AgentSettings(
            channels = listOf(chFast, chSlow, chLive),
            fastProviderId = "ch_fast",
            fastModel = "qwen2.5-vl-7b",
            slowMode = "custom",
            slowProviderId = "ch_slow",
            slowModel = "anthropic/claude-sonnet-4",
            slowReasoningEffort = "high",
            playbookEnabled = true,
        )
        val resolvedDual = AgentSettingsLogic.normalizeAndResolve(dualCfg)
        assertFalse(resolvedDual.fastIsRealtime)
        assertTrue(resolvedDual.slowEnabled)
        assertFalse(resolvedDual.slowInheritKey)
        assertEquals("ENC_SLOW", resolvedDual.slowEncryptedApiKey)

        val dualPayload = AgentSettingsLogic.buildRemoteConfigPayload(
            settings = resolvedDual.settings,
            plainApiKey = "sk-fast",
            plainSlowApiKey = "sk-slow",
            plainAsrApiKey = "",
            includeSecrets = true,
        )
        assertEquals("http://127.0.0.1:8000/v1", dualPayload.getString("url"))
        assertEquals("qwen2.5-vl-7b", dualPayload.getString("model"))
        assertEquals("sk-fast", dualPayload.getString("token"))
        val slowJson = dualPayload.getJSONObject("playfast").getJSONObject("slow_llm")
        assertTrue(slowJson.getBoolean("enabled"))
        assertEquals("https://openrouter.ai/api/v1", slowJson.getString("url"))
        assertEquals("anthropic/claude-sonnet-4", slowJson.getString("model"))
        assertEquals("sk-slow", slowJson.getString("token"))
        assertEquals("high", slowJson.getString("reasoning_effort"))

        // Switching Fast Brain to Gemini Live auto-collapses Slow Brain
        val liveResolved = AgentSettingsLogic.normalizeAndResolve(
            dualCfg.copy(fastProviderId = "ch_live", fastModel = "gemini-2.0-flash-live-001"),
        )
        assertTrue(liveResolved.fastIsRealtime)
        assertFalse(liveResolved.slowEnabled)

        // 3. `/models` endpoint URL builder & JSON parser via JNI
        assertEquals(
            "https://openrouter.ai/api/v1/models",
            AgentSettingsLogic.buildOpenAiModelsUrl("https://openrouter.ai/api/v1/"),
        )
        assertEquals("", AgentSettingsLogic.buildOpenAiModelsUrl("wss://api.openai.com/v1/realtime"))
        val parsedModels = AgentSettingsLogic.parseOpenAiModelsResponse(
            """{"data":[{"id":"qwen-vl-max"},{"id":"claude-sonnet-4"},{"id":"qwen-vl-max"}]}""",
        )
        assertEquals(listOf("qwen-vl-max", "claude-sonnet-4"), parsedModels)

        // 4. Playbook undo toast & clear lifecycle via JNI Reducer
        val reducer = AgentProtocolReducer()
        reducer.updateSettingsMeta(true, true, true, false, "auto")
        reducer.onTunnelMessage(5, """{"available":true}""", nowMs = 100L)
        reducer.onTunnelMessage(
            1,
            """{"type":"playbook.learned","data":{"id":"pb_77","label":"wegame.exe","rule":"桌面图标需双击","source":"auto","count":5}}""",
            nowMs = 200L,
        )
        assertTrue(reducer.state.hasPlaybookToast)
        assertEquals("pb_77", reducer.state.playbookToastId)
        assertEquals(5, reducer.state.playbookCount)
        val undoFx = reducer.undoPlaybookEntry()
        assertFalse(reducer.state.hasPlaybookToast)
        assertTrue(undoFx.any { it is AgentSideEffect.SendTunnel && it.json.contains("playbook.undo") })
        val clearFx = reducer.clearPlaybook()
        assertEquals(0, reducer.state.playbookCount)
        assertTrue(clearFx.any { it is AgentSideEffect.SendTunnel && it.json.contains("playbook.clear") })

        // 5. Public cleartext HTTP/WS secret leakage guard via JNI
        assertFalse(AgentSettingsLogic.isInsecurePublicCleartextEndpoint("https://api.openai.com/v1", true))
        assertFalse(AgentSettingsLogic.isInsecurePublicCleartextEndpoint("http://127.0.0.1:8000/v1", true))
        assertFalse(AgentSettingsLogic.isInsecurePublicCleartextEndpoint("http://192.168.1.20:8000/v1", true))
        assertTrue(AgentSettingsLogic.isInsecurePublicCleartextEndpoint("http://api.openai.com/v1", true))
        assertTrue(AgentSettingsLogic.isInsecurePublicCleartextEndpoint("ws://api.openai.com/v1/realtime", true))
        val blockedFetch = AgentSettingsLogic.fetchProviderModelsBlocking("http://api.openai.com/v1", "sk-secret")
        assertTrue(blockedFetch.isFailure)
    }

    @Test
    fun providerModelsHostCheckAndBoundedStreamReaderGuardOom() {
        assertTrue(AgentSettingsLogic.isGoogleApiHost("https://generativelanguage.googleapis.com/v1beta/openai/models"))
        assertTrue(AgentSettingsLogic.isGoogleApiHost("https://googleapis.com/v1/models"))
        assertFalse(AgentSettingsLogic.isGoogleApiHost("https://api.openai.com/v1/models"))
        assertFalse(AgentSettingsLogic.isGoogleApiHost("https://evil-googleapis.com/v1/models"))
        assertFalse(AgentSettingsLogic.isGoogleApiHost("https://openrouter.ai/api/v1/models"))

        val small = """{"data":[{"id":"模型-1"}]}""".toByteArray(Charsets.UTF_8)
        assertEquals(
            """{"data":[{"id":"模型-1"}]}""",
            AgentSettingsLogic.readStreamBoundedUtf8(small.inputStream(), maxBytes = 1024),
        )

        val oversized = ByteArray(2048) { 'a'.code.toByte() }
        val err = runCatching {
            AgentSettingsLogic.readStreamBoundedUtf8(oversized.inputStream(), maxBytes = 1024)
        }.exceptionOrNull()
        assertTrue(err != null && (err.message?.contains("上限") == true))
    }
}
