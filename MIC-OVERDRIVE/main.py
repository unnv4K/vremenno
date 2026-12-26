import sys
import threading
import numpy as np
import sounddevice as sd
from PySide6.QtCore import Qt, QTimer
from PySide6.QtWidgets import (QApplication, QMainWindow, QWidget, QVBoxLayout,
    QHBoxLayout, QLabel, QPushButton, QComboBox, QSlider, QGroupBox, QMessageBox)

class AudioEngine:
    def __init__(self):
        self.stream = None
        self.lock = threading.Lock()
        self.params = {"bass": 0.65, "drive": 0.35, "mix": 0.75, "output": 0.65, "bypass": False}
        self.lp = None
        self.sample_rate = 48000

    def set(self, key, value):
        with self.lock:
            self.params[key] = value

    def callback(self, indata, outdata, frames, time, status):
        if status:
            pass
        x = indata.copy()
        with self.lock:
            p = dict(self.params)
        if self.lp is None or len(self.lp) != x.shape[1]:
            self.lp = np.zeros(x.shape[1], dtype=np.float32)
        # One-pole low-frequency extraction, then add controlled harmonics.
        alpha = 1.0 - np.exp(-2.0 * np.pi * 145.0 / self.sample_rate)
        low = np.empty_like(x)
        for i in range(len(x)):
            self.lp += alpha * (x[i] - self.lp)
            low[i] = self.lp
        processed = x + low * (p["bass"] * 3.2)
        drive = 1.0 + p["drive"] * 18.0
        processed = np.tanh(processed * drive) / np.tanh(drive)
        if p["bypass"]:
            processed = x
        else:
            processed = x * (1.0 - p["mix"]) + processed * p["mix"]
        # Fast peak limiter and conservative output ceiling.
        peak = np.max(np.abs(processed), axis=1, keepdims=True)
        gain = np.minimum(1.0, 0.88 / np.maximum(peak, 1e-6))
        processed *= gain
        processed *= p["output"] * 0.85
        outdata[:] = np.clip(processed, -0.95, 0.95)

    def start(self, input_id, output_id):
        self.stop()
        info = sd.query_devices(input_id)
        self.sample_rate = int(info["default_samplerate"] or 48000)
        channels = max(1, min(2, int(info["max_input_channels"])))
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
        self.name = QLabel(title)
        self.value_label = QLabel(f"{value}{suffix}")
        self.value_label.setAlignment(Qt.AlignRight)
        top.addWidget(self.name)
        top.addWidget(self.value_label)
        layout.addLayout(top)
        self.slider = QSlider(Qt.Horizontal)
        self.slider.setRange(minimum, maximum)
        self.slider.setValue(value)
        self.slider.valueChanged.connect(self.update_value)
        if changed:
            self.slider.valueChanged.connect(changed)
        layout.addWidget(self.slider)
        self.suffix = suffix

    def update_value(self, value):
        self.value_label.setText(f"{value}{self.suffix}")

class MainWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        self.engine = AudioEngine()
        self.setWindowTitle("MIC OVERDRIVE")
        self.setMinimumWidth(520)
        root = QWidget()
        self.setCentralWidget(root)
        layout = QVBoxLayout(root)
        title = QLabel("MIC OVERDRIVE")
        title.setObjectName("title")
        layout.addWidget(title)
        subtitle = QLabel("Real-time microphone effects • Virtual cable output")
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
        gl.addWidget(QLabel("Микрофон"))
        gl.addWidget(self.input_box)
        gl.addWidget(QLabel("Выход (выбери CABLE Input / виртуальный кабель)"))
        gl.addWidget(self.output_box)
        layout.addWidget(group)

        preset_row = QHBoxLayout()
        preset_row.addWidget(QLabel("ПРЕСЕТ"))
        self.preset = QComboBox()
        self.preset.addItems(["Custom", "Глубокий бас", "Перегруз", "Радио-монстр", "Чистый"])
        self.preset.currentTextChanged.connect(self.apply_preset)
        preset_row.addWidget(self.preset, 1)
        layout.addLayout(preset_row)

        self.bass = SliderRow("BASS", 0, 100, 65, "%", lambda v: self.engine.set("bass", v / 100))
        self.drive = SliderRow("OVERDRIVE", 0, 100, 35, "%", lambda v: self.engine.set("drive", v / 100))
        self.mix = SliderRow("EFFECT MIX", 0, 100, 75, "%", lambda v: self.engine.set("mix", v / 100))
        self.output = SliderRow("OUTPUT LEVEL", 0, 100, 65, "%", lambda v: self.engine.set("output", v / 100))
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
        note = QLabel("Важно: в игре выбери виртуальный кабель как микрофон. Начинай с низкой громкости.")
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
            QLabel#note { color:#8e96a3; font-size:9pt; }
        """)

    def apply_preset(self, name):
        presets = {
            "Глубокий бас": (85, 18, 85, 60),
            "Перегруз": (45, 88, 90, 48),
            "Радио-монстр": (72, 65, 100, 42),
            "Чистый": (10, 0, 0, 65),
        }
        if name in presets:
            for widget, value in zip((self.bass, self.drive, self.mix, self.output), presets[name]):
                widget.slider.setValue(value)

    def start_audio(self):
        if not self.inputs or not self.outputs:
            QMessageBox.warning(self, "Audio devices", "Не найдены аудиоустройства.")
            return
        try:
            self.engine.start(self.input_box.currentData(), self.output_box.currentData())
            self.start_button.setEnabled(False)
            self.stop_button.setEnabled(True)
            self.status.setText("● LIVE — обработка включена")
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
