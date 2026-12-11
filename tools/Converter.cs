// SPDX-License-Identifier: MPL-2.0
using System;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows.Forms;

internal sealed class Converter : Form {
    readonly TextBox dna = new TextBox(), portrait = new TextBox(), display = new TextBox(),
        author = new TextBox(), id = new TextBox(), log = new TextBox();
    readonly ComboBox gender = new ComboBox();
    readonly Button start = new Button();
    readonly Panel inputs = new Panel();
    readonly ProgressBar progress = new ProgressBar();
    readonly string root = AppDomain.CurrentDomain.BaseDirectory;
    bool busy;

    static Control Add(Control parent, Control item, int x, int y, int w, int h, string caption) {
        item.SetBounds(x, y, w, h);
        item.Text = caption;
        parent.Controls.Add(item);
        return item;
    }

    void Row(string caption, Control field, int y, string filter = null) {
        Add(inputs, new Label(), 0, y+4, 160, 28, caption);
        Add(inputs, field, 164, y, filter == null ? 460 : 346, 28, "");
        if (filter == null) return;
        var button = Add(inputs, new Button(), 516, y-1, 108, 31, "选择 Browse");
        button.Click += delegate {
            using (var pick = new OpenFileDialog { Filter = filter, CheckFileExists = true, RestoreDirectory = true }) {
                if (pick.ShowDialog(this) == DialogResult.OK) field.Text = pick.FileName;
            }
        };
    }

    Converter() {
        Text = "MetaHead Studio | Converter";
        Font = new Font("Microsoft YaHei UI", 9.5f);
        AutoScaleDimensions = new SizeF(96,96);
        AutoScaleMode = AutoScaleMode.Dpi;
        FormBorderStyle = FormBorderStyle.FixedDialog;
        StartPosition = FormStartPosition.CenterScreen;
        MaximizeBox = false;
        ClientSize = new Size(680, 586);
        Add(this, new Label(), 26, 19, 628, 42, "MetaHuman  →  MetaHead").Font = new Font(Font.FontFamily, 17f, FontStyle.Bold);
        Add(this, new Label(), 28, 64, 630, 30, "选择 DCC 里的 head.dna 和正方形 PNG 肖像。Select head.dna and a square PNG.");
        Add(this, inputs, 28, 98, 630, 248, "");
        Row("头部 Head DNA", dna, 1, "MetaHuman DNA|head.dna");
        Row("肖像 Portrait", portrait, 41, "PNG|*.png");
        Row("角色名 Display name", display, 81);
        Row("作者 Author", author, 121);
        Row("性别 Gender", gender, 161);
        gender.DropDownStyle = ComboBoxStyle.DropDownList;
        gender.Items.AddRange(new string[] { "女性 Female", "男性 Male" });
        Row("头包 ID / Pack ID", id, 201);
        id.Text = "head-" + Guid.NewGuid().ToString("N").Substring(0,12);
        Add(this, new Label(), 28, 341, 630, 28, "更新同一头包时请沿用原 ID。Reuse the same ID when updating a pack.");
        Add(this, start, 28, 375, 624, 40, "选择保存位置并转换   /   Save as MO2 ZIP");
        start.Click += delegate { Run(); };
        Add(this, progress, 28, 425, 624, 6, "");
        log.Multiline = true;
        log.ReadOnly = true;
        log.ScrollBars = ScrollBars.Vertical;
        Add(this, log, 28, 444, 624, 116, "就绪 Ready");
        FormClosing += delegate(object sender, FormClosingEventArgs e) { if (busy) e.Cancel = true; };
    }

    static string Quote(string arg) {
        if (arg.IndexOfAny(new char[] {'"', '\r', '\n', '\0'}) >= 0) throw new ArgumentException("Invalid input / 输入含无效字符");
        return "\"" + arg + new string('\\', arg.Length - arg.TrimEnd('\\').Length) + "\"";
    }

    ProcessStartInfo Command(string output) {
        string key = id.Text.Trim();
        if (!Regex.IsMatch(key, @"^[a-z0-9][a-z0-9_-]{1,39}$"))
            throw new ArgumentException("ID 格式 / ID format: a-z, 0-9, _ or - (2–40)");
        string prefix;
        using (var sha = SHA256.Create())
            prefix = "H" + BitConverter.ToString(sha.ComputeHash(Encoding.ASCII.GetBytes(key))).Replace("-", "").Substring(0,11);
        var args = new string[] { "-B", "-X", "utf8", "-u", Path.Combine(root,"creator","convert.py"),
            Path.GetDirectoryName(Path.GetFullPath(dna.Text.Trim())), output, "--id="+key, "--prefix="+prefix,
            "--name="+display.Text.Trim(), "--author="+author.Text.Trim(), "--portrait="+Path.GetFullPath(portrait.Text.Trim()),
            gender.SelectedIndex == 0 ? "--gender=female" : "--gender=male" };
        return new ProcessStartInfo(Path.Combine(root,"runtime","python.exe"), string.Join(" ",args.Select(Quote))) {
            UseShellExecute = false, WorkingDirectory = root, CreateNoWindow = true,
            RedirectStandardError = true, RedirectStandardOutput = true,
            StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8
        };
    }

    void Report(string line) {
        if (line == null || IsDisposed) return;
        BeginInvoke((Action)delegate {
            log.AppendText(line + Environment.NewLine);
            if (Regex.IsMatch(line, @"^\[[1-5]/5\]")) progress.Value = (line[1]-'1')*20;
        });
    }

    async void Run() {
        try {
            if (busy) return;
            if (!File.Exists(dna.Text.Trim()) || !String.Equals(Path.GetFileName(dna.Text.Trim()),"head.dna",StringComparison.OrdinalIgnoreCase)
                || !File.Exists(portrait.Text.Trim()) || gender.SelectedIndex < 0 || String.IsNullOrWhiteSpace(display.Text) || String.IsNullOrWhiteSpace(author.Text))
                throw new ArgumentException("请选择 head.dna、肖像和性别，并填写角色名与作者。Complete all fields.");
            string dest;
            using (var save = new SaveFileDialog { Filter="MO2 ZIP|*.zip", DefaultExt="zip", FileName=id.Text.Trim()+".zip", OverwritePrompt=false, RestoreDirectory=true }) {
                if (save.ShowDialog(this) != DialogResult.OK) return;
                dest = save.FileName;
            }
            if (File.Exists(dest)) throw new IOException("请选择未使用的文件名。Choose a new filename.");
            var cmd = Command(dest);
            busy = true;
            inputs.Enabled = start.Enabled = false;
            progress.Value = 0;
            log.Clear();
            using (var process = new Process { StartInfo = cmd }) {
                process.OutputDataReceived += (s,e) => Report(e.Data);
                process.ErrorDataReceived += (s,e) => Report(e.Data);
                process.Start();
                process.BeginOutputReadLine();
                process.BeginErrorReadLine();
                await System.Threading.Tasks.Task.Run(() => process.WaitForExit());
                if (process.ExitCode != 0 || !File.Exists(dest)) {
                    log.AppendText("转换失败，请检查以上提示。Conversion failed. See details above.");
                    return;
                }
                progress.Value = 100;
                log.AppendText("完成 / Ready for MO2" + Environment.NewLine + dest);
            }
        } catch (Exception error) { log.AppendText(Environment.NewLine + error.Message + Environment.NewLine); }
        finally { busy = false; inputs.Enabled = start.Enabled = true; }
    }

    [STAThread]
    static int Main(string[] args) {
        Application.EnableVisualStyles();
        Application.SetCompatibleTextRenderingDefault(false);
        using (var form = new Converter()) {
            if (args.Length == 1 && args[0] == "--self-test") {
                form.dna.Text = Path.Combine(form.root, "测试 A", "head.dna");
                form.portrait.Text = Path.Combine(form.root, "测试 A", "preview.png");
                form.display.Text = "River 银";
                form.author.Text = "Example";
                form.gender.SelectedIndex = 1;
                var cmd = form.Command("Example.zip");
                return File.Exists(cmd.FileName) && cmd.Arguments.Contains("--gender=male") && cmd.Arguments.Contains("River 银") ? 0 : 1;
            }
            Application.Run(form);
            return 0;
        }
    }
}
