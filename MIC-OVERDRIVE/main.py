import sys
import threading
import numpy as np
import sounddevice as sd
from PySide6.QtCore import Qt
from PySide6.QtWidgets import (QApplication, QMainWindow, QWidget, QVBoxLayout,
    QHBoxLayout, QLabel, QPushButton, QComboBox, QSlider, QGroupBox, QMessageBox)

VIRTUAL_OUTPUT_HINTS = ("cable input", "vb-audio", "voicemeeter", "virtual")

class AudioEngine:
    def __init__(self):
        self.stream = None
        self.lock = threading.Lock()
        self.params = {"bass_db": 12.0, "drive": 0.18, "mix": 0.8, "output": 0.60}
        self.lp = None
        self.sample_rate = 48000

    def set(self, key, value):
        with self.lock:
            self.params[key] = value

    def callback(self, indata, outdata, frames, time, status):
        x = indata.copy()
        with self.lock:
            p = dict(self.params)
        if self.lp is None or self.lp.shape[0] != x.shape[1]:
            self.lp = np.zeros(x.shape[1], dtype=np.float32)

        # A genuine low-shelf-style bass boost: add the low-frequency band
        # with gain expressed in dB (0 to +18 dB), rather than a subtle percentage.
        cutoff = 130.0
        alpha = 1.0 - np.exp(-2.0 * np.pi * cutoff / self.sample_rate)
        low = np.empty_like(x)
        for i in range(frames):
            self.lp += alpha * (x[i] - self.lp)
            low[i] = self.lp
        bass_linear = 10.0 ** (p["bass_db"] / 20.0) - 1.0
        eq = x + low * bass_linear

        # Saturation is a separate effect, blended with the EQ signal.
        drive = 1.0 + p["drive"] * 10.0
        saturated = np.tanh(eq * drive)
        saturated /= max(np.tanh(drive), 1e-6)
        processed = eq * (1.0 - p["mix"]) + saturated * p["mix"]

        # Block peak limiter and conservative output ceiling.
        peak = float(np.max(np.abs(processed))) if processed.size else 0.0
        if peak > 0.90:
            processed *= 0.90 / peak
        processed *= p["output"] * 0.90
        outdata[:] = np.clip(processed, -0.90, 0.90)

    def start(self, input_id, output_id):
        self.stop()
        input_info = sd.query_devices(input_id)
        output_info = sd.query_devices(output_id)
        self.sample_rate = int(input_info["default_samplerate"] or 48000)
        in_channels = max(1, min(2, int(input_info["max_input_channels"])))
        out_channels = max(1, min(2, int(output_info["max_output_channels"])))
        channels = min(in_channels, out_channels)
        self.lp = None
        self.stream = sd.Stream(device=(input_id, output_id),
            samplerate=self.sample_rate, blocksize=256,
            channels=(channels, channels), dtype="float32",
            callback=self.callback, latency="low")
        self.stream.start()

    def stop(self):
        if self.stream:
            try:
                self.stream.stop()
                self.stream.close()
            finally:
                self.stream = None

class SliderRow(QWidget):
    def __init__(self, title, minimum, maximum, value, suffix="", changed=None):
        super().__init__()
        layout = QVBoxLayout(self)
        layout.setContentsMargins(0, 4, 0, 4)
        top = QHBoxLayout()
        top.addWidget(QLabel(title))
        self.value_label = QLabel(f"{value}{suffix}")
        self.value_label.setAlignment(Qt.AlignRight)
        top.addWidget(self.value_label)
        layout.addLayout(top)
        self.slider = QSlider(Qt.Horizontal)
        self.slider.setRange(minimum, maximum)
        self.slider.setValue(value)
        self.slider.valueChanged.connect(lambda v: self.value_label.setText(f"{v}{suffix}"))
        if changed:
            self.slider.valueChanged.connect(changed)
        layout.addWidget(self.slider)

class MainWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        self.engine = AudioEngine()
        self.setWindowTitle("MIC OVERDRIVE")
        self.setMinimumWidth(540)
        root = QWidget()
        self.setCentralWidget(root)
        layout = QVBoxLayout(root)
        title = QLabel("MIC OVERDRIVE")
        title.setObjectName("title")
        layout.addWidget(title)
        subtitle = QLabel("REAL-TIME MIC EQ / SATURATION")
        subtitle.setObjectName("subtitle")
        layout.addWidget(subtitle)

        devices = sd.query_devices()
        self.inputs = [(i, d["name"]) for i, d in enumerate(devices) if d["max_input_channels"] > 0]
        self.outputs = [(i, d["name"]) for i, d in enumerate(devices) if d["max_output_channels"] > 0]
        group = QGroupBox("AUDIO ROUTING")
        gl = QVBoxLayout(group)
        self.input_box = QComboBox()
        self.output_box = QComboBox()
        for i, name in self.inputs:
            self.input_box.addItem(name, i)
        for i, name in self.outputs:
            self.output_box.addItem(name, i)
        # Prefer VB-CABLE's playback endpoint so the processed mic is not played
        # back through the user's headphones/speakers.
        for index, name in self.outputs:
            if "cable input" in name.lower() or "vb-audio" in name.lower():
                self.output_box.setCurrentIndex(self.output_box.findData(index))
                break
        gl.addWidget(QLabel("Вход — физический микрофон"))
        gl.addWidget(self.input_box)
        gl.addWidget(QLabel("Выход — только виртуальный кабель (например, CABLE Input)"))
        gl.addWidget(self.output_box)
        layout.addWidget(group)

        preset_row = QHBoxLayout()
        preset_row.addWidget(QLabel("ПРЕСЕТ"))
        self.preset = QComboBox()
        self.preset.addItems(["Custom", "BASS MONSTER", "CLIPPED RADIO", "DIRTY VOICE", "Clean"])
        self.preset.currentTextChanged.connect(self.apply_preset)
        preset_row.addWidget(self.preset, 1)
        layout.addLayout(preset_row)

        self.bass = SliderRow("BASS BOOST", 0, 18, 12, " dB", lambda v: self.engine.set("bass_db", float(v)))
        self.drive = SliderRow("SATURATION", 0, 100, 18, "%", lambda v: self.engine.set("drive", v / 100))
        self.mix = SliderRow("EFFECT MIX", 0, 100, 80, "%", lambda v: self.engine.set("mix", v / 100))
        self.output = SliderRow("OUTPUT LEVEL", 0, 100, 60, "%", lambda v: self.engine.set("output", v / 100))
        for w in (self.bass, self.drive, self.mix, self.output):
            layout.addWidget(w)

        buttons = QHBoxLayout()
        self.start_button = QPushButton("START")
        self.stop_button = QPushButton("STOP")
        self.stop_button.setEnabled(False)
        self.start_button.clicked.connect(self.start_audio)
        self.stop_button.clicked.connect(self.stop_audio)
        buttons.addWidget(self.start_button)
        buttons.addWidget(self.stop_button)
        layout.addLayout(buttons)
        self.status = QLabel("● STOPPED")
        self.status.setObjectName("status")
        layout.addWidget(self.status)
        note = QLabel("Звук НЕ выводится в наушники: выбери CABLE Input здесь, а CABLE Output — микрофоном в игре. Если выбрать наушники как выход, услышишь себя.")
        note.setWordWrap(True)
        note.setObjectName("note")
        layout.addWidget(note)

        self.setStyleSheet("""
            QMainWindow, QWidget { background:#101216; color:#e7e9ed; font-family:Segoe UI; font-size:10pt; }
            QLabel#title { font-size:25pt; font-weight:800; letter-spacing:2px; color:#f3f4f6; }
            QLabel#subtitle { color:#9299a5; margin-bottom:12px; }
            QGroupBox { border:1px solid #343943; border-radius:8px; margin-top:10px; padding:10px; font-weight:700; color:#aeb6c3; }
            QComboBox { background:#1b2028; border:1px solid #3a414d; border-radius:5px; padding:8px; }
            QSlider::groove:horizontal { height:5px; background:#303641; border-radius:2px; }
            QSlider::handle:horizontal { background:#d5d9df; width:15px; margin:-5px 0; border-radius:7px; }
            QPushButton { background:#d9dde3; color:#111318; border:0; border-radius:6px; padding:12px; font-weight:800; }
            QPushButton:disabled { background:#343943; color:#777f8b; }
            QLabel#status { color:#e3a34b; font-weight:700; padding:5px 0; }
            QLabel#note { color:#aeb6c3; font-size:9pt; }
        """)

    def apply_preset(self, name):
        presets = {
            "BASS MONSTER": (18, 28, 100, 48),
            "CLIPPED RADIO": (10, 82, 100, 38),
            "DIRTY VOICE": (14, 62, 95, 42),
            "Clean": (0, 0, 100, 60),
        }
        if name in presets:
            for widget, value in zip((self.bass, self.drive, self.mix, self.output), presets[name]):
                widget.slider.setValue(value)

    def start_audio(self):
        if not self.inputs or not self.outputs:
            QMessageBox.warning(self, "Audio devices", "Не найдены аудиоустройства.")
            return
        output_name = self.output_box.currentText().lower()
        if not any(hint in output_name for hint in VIRTUAL_OUTPUT_HINTS):
            QMessageBox.warning(self, "Нужен виртуальный кабель",
                "Выбран обычный аудиовыход. Чтобы не слышать собственный микрофон, выбери CABLE Input (VB-Audio Virtual Cable). В игре затем выбери CABLE Output.")
            return
        try:
            self.engine.start(self.input_box.currentData(), self.output_box.currentData())
            self.start_button.setEnabled(False)
            self.stop_button.setEnabled(True)
            self.status.setText("● LIVE — VIRTUAL OUTPUT")
            self.status.setStyleSheet("color:#65d18a; font-weight:700;")
        except Exception as e:
            QMessageBox.critical(self, "Не удалось запустить аудио", str(e))

    def stop_audio(self):
        self.engine.stop()
        self.start_button.setEnabled(True)
        self.stop_button.setEnabled(False)
        self.status.setText("● STOPPED")
        self.status.setStyleSheet("color:#e3a34b; font-weight:700;")

    def closeEvent(self, event):
        self.engine.stop()
        event.accept()

if __name__ == "__main__":
    app = QApplication(sys.argv)
    window = MainWindow()
    window.show()
    sys.exit(app.exec())
