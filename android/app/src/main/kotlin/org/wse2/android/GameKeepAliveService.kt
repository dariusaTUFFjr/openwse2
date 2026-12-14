package org.wse2.android

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.IBinder

// While the game runs, a foreground service in its own `:recomp` process keeps Android from ending
// that process as soon as the player switches to another app (a 2 GB background app is the first one
// Android frees memory from). It does nothing else: RecompGameActivity starts it and the process ends
// with the game. Not sticky: a game Android ended anyway cannot be resumed.
class GameKeepAliveService : Service() {

    override fun attachBaseContext(newBase: Context) {
        super.attachBaseContext(AppLanguage.wrap(newBase))
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val manager = getSystemService(NotificationManager::class.java)
        manager.createNotificationChannel(
            NotificationChannel(
                CHANNEL,
                AppLanguage.getString(this, R.string.game_running_channel),
                NotificationManager.IMPORTANCE_LOW
            )
        )
        val notification = Notification.Builder(this, CHANNEL)
            .setSmallIcon(android.R.drawable.ic_media_play)
            .setContentTitle(AppLanguage.getString(this, R.string.game_running_title))
            .setContentText(AppLanguage.getString(this, R.string.game_running_text))
            .setOngoing(true)
            .build()
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
                startForeground(ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE)
            } else {
                startForeground(ID, notification)
            }
        } catch (_: Exception) {
            // Refused (started too late in the background): the game runs on without it.
            stopSelf()
        }
        return START_NOT_STICKY
    }

    companion object {
        private const val CHANNEL = "game_running"
        private const val ID = 4101

        fun start(context: Context) {
            try {
                context.startForegroundService(Intent(context, GameKeepAliveService::class.java))
            } catch (_: Exception) {
                // Android refused the start: the game runs on without it.
            }
        }

        fun stop(context: Context) {
            context.stopService(Intent(context, GameKeepAliveService::class.java))
        }
    }
}
