#include "MusicMenu.h"
#include "core/display.h"
#include "core/mykeyboard.h" // for check(), NextPress/PrevPress/EscPress
#include "core/sd_functions.h"
#include "core/utils.h"
#include <interface.h>

#include <AudioFileSourceBuffer.h>
#include <AudioFileSourceSD.h>
#include <AudioGeneratorMP3.h>
#include <AudioOutputI2SNoDAC.h>

static AudioFileSourceSD *audioFile = nullptr;
static AudioFileSourceBuffer *audioBuffer = nullptr;
static AudioGeneratorMP3 *mp3 = nullptr;
static AudioOutputI2SNoDAC *audioOut = nullptr;
static float volume = 0.6f; // 0.0 - 1.0
static constexpr size_t AUDIO_BUFFER_BYTES = 4096;

void MusicMenu::optionsMenu() {
    String picked = loopSD(SD, true, "mp3", "/MUSIC");
    if (picked != "") playScreen(picked);
    addOptionToMainMenu();
}

// Simple animated bar visualizer -- not a real spectrum analyzer (that needs
// an FFT on the decoded samples, heavier than this board needs), just a
// cheap "something is happening" animation that updates every redraw.
static void drawVisualizer(int x, int y, int w, int h) {
    const int BARS = 10;
    int barW = w / BARS;
    for (int i = 0; i < BARS; i++) {
        int barH = 4 + random(h - 4);
        int bx = x + i * barW;
        tft.fillRect(bx, y + h - barH, barW - 2, barH, bruceConfig.priColor);
        tft.fillRect(bx, y, barW - 2, h - barH, bruceConfig.bgColor);
    }
}

void MusicMenu::playScreen(String filepath) {
    audioFile = new AudioFileSourceSD(filepath.c_str());
    audioBuffer = new AudioFileSourceBuffer(audioFile, AUDIO_BUFFER_BYTES);
    audioOut = new AudioOutputI2SNoDAC();

    // AudioOutputI2SNoDAC still needs all 3 I2S pins via SetPinout(bclk,
    // wclk, dout). BCLK (0) and WCLK (15) are unused dummy pins -- nothing
    // is wired to them. DOUT (22) is the real, confirmed audio signal pin
    // going to the PAM8403.
    audioOut->SetPinout(0, 15, 22);
    audioOut->SetGain(volume);

    mp3 = new AudioGeneratorMP3();
    mp3->begin(audioBuffer, audioOut);

    String name = filepath.substring(filepath.lastIndexOf('/') + 1);
    if (name.length() > 28) name = name.substring(0, 27) + "~";

    bool playing = true;
    uint32_t lastRedraw = 0;
    const uint32_t REDRAW_MS = 150;

    while (playing) {
        if (mp3->isRunning()) {
            if (!mp3->loop()) {
                mp3->stop();
                playing = false;
            }
        } else {
            playing = false;
        }

        if (check(EscPress)) {
            mp3->stop();
            playing = false;
        }
        if (check(NextPress)) { // volume up
            volume = min(1.0f, volume + 0.05f);
            audioOut->SetGain(volume);
        }
        if (check(PrevPress)) { // volume down
            volume = max(0.0f, volume - 0.05f);
            audioOut->SetGain(volume);
        }

        // Redraw the whole screen on a timer instead of once at the start,
        // so a stray partial redraw elsewhere in the firmware can't leave
        // this screen stuck blank -- it heals itself every ~150ms.
        uint32_t now = millis();
        if (playing && now - lastRedraw >= REDRAW_MS) {
            lastRedraw = now;

            tft.fillScreen(TFT_BLACK);
            tft.setTextColor(TFT_WHITE, TFT_BLACK);
            tft.setTextDatum(MC_DATUM);
            tft.drawString(name, tftWidth / 2, 24, 2);

            drawVisualizer(20, tftHeight / 2 - 30, tftWidth - 40, 60);

            tft.drawString("Vol: " + String((int)(volume * 100)) + "%", tftWidth / 2, tftHeight - 44, 2);
            tft.drawString("UP/DOWN=Vol  BACK=Stop", tftWidth / 2, tftHeight - 20, 1);
        }

        delay(10);
    }

    delete mp3;
    mp3 = nullptr;
    delete audioOut;
    audioOut = nullptr;
    delete audioBuffer;
    audioBuffer = nullptr;
    delete audioFile;
    audioFile = nullptr;
}

void MusicMenu::drawIcon(float scale) {
    clearIconArea();
    int noteH = scale * 50;
    int noteW = max(2, (int)(scale * 6));
    int headR = max(4, (int)(scale * 10));

    int x = iconCenterX - noteW / 2;
    int yTop = iconCenterY - noteH / 2;

    tft.fillRect(x, yTop, noteW, noteH, bruceConfig.priColor);
    tft.fillCircle(x - headR + noteW, yTop + noteH - headR / 2, headR, bruceConfig.priColor);
    tft.fillRect(x, yTop, noteW * 4, noteW, bruceConfig.priColor);
}
