using System.Diagnostics;
using System.Drawing;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows.Forms;

namespace TgWindowClicker;

internal static class Program
{
    [STAThread]
    static void Main()
    {
        ApplicationConfiguration.Initialize();
        Application.Run(new MainForm());
    }
}

internal sealed class WindowItem
{
    public IntPtr Handle { get; init; }
    public string Title { get; init; } = "";
    public string ProcessName { get; init; } = "";
    public override string ToString() => $"{Title}  [{ProcessName}]";
}

internal sealed class MainForm : Form
{
    [DllImport("user32.dll")] private static extern bool EnumWindows(EnumWindowsProc callback, IntPtr extra);
    private delegate bool EnumWindowsProc(IntPtr hwnd, IntPtr lParam);
    [DllImport("user32.dll")] private static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern int GetWindowText(IntPtr hwnd, StringBuilder text, int max);
    [DllImport("user32.dll")] private static extern bool GetClientRect(IntPtr hwnd, out RECT rect);
    [DllImport("user32.dll")] private static extern bool PrintWindow(IntPtr hwnd, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] private static extern bool PostMessage(IntPtr hwnd, uint msg, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")] private static extern bool ClientToScreen(IntPtr hwnd, ref POINT point);
    [DllImport("user32.dll")] private static extern bool ScreenToClient(IntPtr hwnd, ref POINT point);
    [DllImport("user32.dll")] private static extern IntPtr WindowFromPoint(POINT point);
    [DllImport("user32.dll")] private static extern bool IsChild(IntPtr parent, IntPtr child);
    [DllImport("user32.dll")] private static extern bool IsWindow(IntPtr hwnd);
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint processId);

    [StructLayout(LayoutKind.Sequential)] private struct RECT { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)] private struct POINT { public int X, Y; public POINT(int x, int y) { X = x; Y = y; } }
    private const uint PW_RENDERFULLCONTENT = 2;
    private const uint WM_MOUSEMOVE = 0x0200, WM_LBUTTONDOWN = 0x0201, WM_LBUTTONUP = 0x0202;
    private const int MK_LBUTTON = 0x0001;
    private static readonly uint OwnProcessId = (uint)Environment.ProcessId;

    private readonly ComboBox windows = new() { DropDownStyle = ComboBoxStyle.DropDownList, Width = 390 };
    private readonly PictureBox preview = new() { Dock = DockStyle.Fill, BackColor = Color.FromArgb(22, 24, 28), SizeMode = PictureBoxSizeMode.Zoom, Cursor = Cursors.Cross };
    private readonly NumericUpDown interval = new() { Minimum = 1, Maximum = 3600, Value = 7, Width = 80 };
    private readonly Label pointLabel = new() { AutoSize = true, Text = "Точка: не выбрана" };
    private readonly Label status = new() { AutoSize = true, Text = "Выбери окно Telegram Desktop и точку на предпросмотре." };
    private readonly Button refreshButton = new() { Text = "Обновить окна", AutoSize = true };
    private readonly Button startButton = new() { Text = "Старт", AutoSize = true, Enabled = false };
    private readonly Button stopButton = new() { Text = "Стоп", AutoSize = true, Enabled = false };
    private readonly System.Windows.Forms.Timer captureTimer = new() { Interval = 500 };
    private System.Threading.Timer? clickTimer;
    private IntPtr selectedHwnd;
    private Bitmap? currentFrame;
    private Point? clickPoint;
    private volatile bool running;
    private int activeIntervalSeconds = 7;

    public MainForm()
    {
        Text = "Telegram Window Clicker";
        Width = 1050; Height = 720; MinimumSize = new Size(760, 520);
        BackColor = Color.FromArgb(29, 31, 36); ForeColor = Color.Gainsboro;
        Font = new Font("Segoe UI", 9F);

        var top = new FlowLayoutPanel { Dock = DockStyle.Top, Height = 48, Padding = new Padding(10, 8, 8, 4), BackColor = Color.FromArgb(37, 40, 46), WrapContents = false };
        top.Controls.Add(new Label { Text = "Окно:", AutoSize = true, Margin = new Padding(0, 7, 5, 0) });
        top.Controls.Add(windows); top.Controls.Add(refreshButton);
        top.Controls.Add(new Label { Text = "Интервал, сек:", AutoSize = true, Margin = new Padding(14, 7, 5, 0) });
        top.Controls.Add(interval); top.Controls.Add(startButton); top.Controls.Add(stopButton);

        var bottom = new FlowLayoutPanel { Dock = DockStyle.Bottom, Height = 42, Padding = new Padding(10, 8, 8, 4), BackColor = Color.FromArgb(37, 40, 46), WrapContents = false };
        bottom.Controls.Add(pointLabel); bottom.Controls.Add(new Label { Text = "   •   ", AutoSize = true }); bottom.Controls.Add(status);
        Controls.Add(preview); Controls.Add(bottom); Controls.Add(top);

        refreshButton.Click += (_, _) => RefreshWindows();
        windows.SelectedIndexChanged += (_, _) => SelectWindow();
        preview.MouseClick += PreviewClicked;
        startButton.Click += (_, _) => StartClicking();
        stopButton.Click += (_, _) => StopClicking("Остановлено.");
        captureTimer.Tick += (_, _) => CaptureSelectedWindow();
        FormClosing += (_, _) => { StopClicking("Закрыто."); captureTimer.Stop(); currentFrame?.Dispose(); };
        RefreshWindows(); captureTimer.Start();
    }

    private static bool IsTelegramProcess(uint processId, out string processName)
    {
        processName = "";
        if (processId == 0 || processId == OwnProcessId) return false;

        try
        {
            using var process = Process.GetProcessById((int)processId);
            processName = process.ProcessName;
            return processName.Equals("Telegram", StringComparison.OrdinalIgnoreCase)
                || processName.Equals("TelegramDesktop", StringComparison.OrdinalIgnoreCase);
        }
        catch
        {
            return false;
        }
    }

    private void RefreshWindows()
    {
        var previous = selectedHwnd;
        windows.Items.Clear();
        var found = new List<WindowItem>();

        EnumWindows((hwnd, _) =>
        {
            if (!IsWindowVisible(hwnd)) return true;

            GetWindowThreadProcessId(hwnd, out uint processId);
            if (!IsTelegramProcess(processId, out string processName)) return true;

            if (!GetClientRect(hwnd, out var r) || r.Right - r.Left < 150 || r.Bottom - r.Top < 120)
                return true;

            var sb = new StringBuilder(512);
            GetWindowText(hwnd, sb, sb.Capacity);
            var title = sb.ToString();
            if (string.IsNullOrWhiteSpace(title)) title = "Telegram Desktop";

            found.Add(new WindowItem { Handle = hwnd, Title = title, ProcessName = processName });
            return true;
        }, IntPtr.Zero);

        foreach (var item in found) windows.Items.Add(item);

        var index = found.FindIndex(x => x.Handle == previous);
        if (index < 0 && found.Count > 0) index = 0;
        if (index >= 0)
        {
            windows.SelectedIndex = index;
            status.Text = $"Найдено окон Telegram: {found.Count}.";
        }
        else
        {
            selectedHwnd = IntPtr.Zero;
            preview.Image = null;
            currentFrame?.Dispose();
            currentFrame = null;
            clickPoint = null;
            pointLabel.Text = "Точка: не выбрана";
            startButton.Enabled = false;
            status.Text = "Telegram Desktop не найден. Открой приложение и нажми «Обновить окна».";
        }
    }

    private void SelectWindow()
    {
        if (running) StopClicking("Окно изменено — остановлено.");
        if (windows.SelectedItem is WindowItem item)
        {
            selectedHwnd = item.Handle;
            clickPoint = null;
            pointLabel.Text = "Точка: не выбрана";
            startButton.Enabled = false;
            status.Text = "Нажми по нужной точке на предпросмотре.";
            CaptureSelectedWindow();
        }
        else selectedHwnd = IntPtr.Zero;
    }

    private void CaptureSelectedWindow()
    {
        if (selectedHwnd == IntPtr.Zero || !IsWindow(selectedHwnd) || !GetClientRect(selectedHwnd, out var r)) return;
        int w = r.Right - r.Left, h = r.Bottom - r.Top;
        if (w < 1 || h < 1 || w > 8000 || h > 8000) return;

        var bmp = new Bitmap(w, h);
        using (var g = Graphics.FromImage(bmp))
        {
            var hdc = g.GetHdc();
            bool ok;
            try { ok = PrintWindow(selectedHwnd, hdc, PW_RENDERFULLCONTENT); }
            finally { g.ReleaseHdc(hdc); }

            if (!ok)
            {
                bmp.Dispose();
                status.Text = "Windows не смог захватить содержимое окна (PrintWindow).";
                return;
            }
        }

        var old = currentFrame;
        currentFrame = bmp;
        preview.Image = bmp;
        old?.Dispose();
    }

    private void PreviewClicked(object? sender, MouseEventArgs e)
    {
        if (currentFrame == null || preview.ClientSize.Width == 0 || preview.ClientSize.Height == 0) return;
        float scale = Math.Min((float)preview.ClientSize.Width / currentFrame.Width, (float)preview.ClientSize.Height / currentFrame.Height);
        float shownW = currentFrame.Width * scale, shownH = currentFrame.Height * scale;
        float left = (preview.ClientSize.Width - shownW) / 2f, top = (preview.ClientSize.Height - shownH) / 2f;
        float x = (e.X - left) / scale, y = (e.Y - top) / scale;
        if (x < 0 || y < 0 || x >= currentFrame.Width || y >= currentFrame.Height) return;

        clickPoint = new Point((int)x, (int)y);
        pointLabel.Text = $"Точка: {clickPoint.Value.X}, {clickPoint.Value.Y}";
        startButton.Enabled = selectedHwnd != IntPtr.Zero && !running;
        status.Text = "Точка выбрана. Можно запускать.";
    }

    private void StartClicking()
    {
        if (selectedHwnd == IntPtr.Zero || clickPoint == null || !IsWindow(selectedHwnd)) return;
        running = true;
        activeIntervalSeconds = (int)interval.Value;
        clickTimer?.Dispose();
        clickTimer = new System.Threading.Timer(_ => SendBackgroundClick(), null, activeIntervalSeconds * 1000, activeIntervalSeconds * 1000);
        startButton.Enabled = false;
        stopButton.Enabled = true;
        windows.Enabled = false;
        refreshButton.Enabled = false;
        status.Text = "Работает. Клик отправляется выбранному окну Telegram.";
        SendBackgroundClick();
    }

    private void SendBackgroundClick()
    {
        if (!running) return;

        if (selectedHwnd == IntPtr.Zero || clickPoint == null || !IsWindow(selectedHwnd))
        {
            if (!IsDisposed && IsHandleCreated)
            {
                try { BeginInvoke(new Action(() => StopClicking("Окно недоступно — остановлено."))); }
                catch (InvalidOperationException) { }
            }
            return;
        }

        // Convert Telegram client coordinates to screen coordinates.
        var p = clickPoint.Value;
        var screenPoint = new POINT(p.X, p.Y);
        if (!ClientToScreen(selectedHwnd, ref screenPoint)) return;

        // Route the click to the child control under the selected point when possible.
        IntPtr target = WindowFromPoint(screenPoint);
        if (target == IntPtr.Zero || (target != selectedHwnd && !IsChild(selectedHwnd, target)))
            target = selectedHwnd;

        var targetPoint = screenPoint;
        if (target != selectedHwnd && !ScreenToClient(target, ref targetPoint))
        {
            target = selectedHwnd;
            targetPoint = new POINT(p.X, p.Y);
        }

        IntPtr lp = (IntPtr)(((targetPoint.Y & 0xFFFF) << 16) | (targetPoint.X & 0xFFFF));
        PostMessage(target, WM_MOUSEMOVE, IntPtr.Zero, lp);
        PostMessage(target, WM_LBUTTONDOWN, (IntPtr)MK_LBUTTON, lp);
        PostMessage(target, WM_LBUTTONUP, IntPtr.Zero, lp);

        SetStatus($"Последний клик: {DateTime.Now:HH:mm:ss}. Следующий через {activeIntervalSeconds} с.");
    }

    private void SetStatus(string message)
    {
        if (IsDisposed || !IsHandleCreated) return;
        if (InvokeRequired)
        {
            try { BeginInvoke(new Action(() => { if (!IsDisposed) status.Text = message; })); }
            catch (InvalidOperationException) { }
        }
        else status.Text = message;
    }

    private void StopClicking(string message)
    {
        running = false;
        clickTimer?.Dispose();
        clickTimer = null;
        stopButton.Enabled = false;
        startButton.Enabled = selectedHwnd != IntPtr.Zero && clickPoint != null;
        windows.Enabled = true;
        refreshButton.Enabled = true;
        status.Text = message;
    }
}
