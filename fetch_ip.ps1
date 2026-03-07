Add-Type -AssemblyName System.Windows.Forms, System.Drawing

# 创建主窗口
$form = New-Object System.Windows.Forms.Form
$form.Text = "IP Fetcher (PS Edition)"
$form.Size = New-Object System.Drawing.Size(300, 180)
$form.StartPosition = "CenterScreen"
$form.FormBorderStyle = "FixedSingle"
$form.MaximizeBox = $false

# 创建按钮
$button = New-Object System.Windows.Forms.Button
$button.Location = New-Object System.Drawing.Point(20, 20)
$button.Size = New-Object System.Drawing.Size(120, 40)
$button.Text = "Check my IP"

# 创建显示框
$edit = New-Object System.Windows.Forms.TextBox
$edit.Location = New-Object System.Drawing.Point(20, 80)
$edit.Size = New-Object System.Drawing.Size(240, 30)
$edit.ReadOnly = $true

$form.Controls.AddRange(@($button, $edit))

# 按钮点击逻辑
$button.Add_Click({
    $button.Enabled = $false
    $button.Text = "Checking..."
    $edit.Text = "Loading..."

    # 在 PowerShell 中，我们可以用 Job 或者直接调用 .NET 的异步方法
    # 这里为了简单演示，直接调用 Invoke-RestMethod (底层也是 .NET)
    # 注意：在复杂的 GUI 中，通常会用 [System.ComponentModel.BackgroundWorker] 防止界面卡死
    try {
        # 对应你 C 代码里的 FetchIP()
        $ip = Invoke-RestMethod -Uri "https://neko.guguan.us.kg/ip" -TimeoutSec 5
        $edit.Text = $ip.ToString().Trim()
    } catch {
        $edit.Text = "Error: " + $_.Exception.Message
    } finally {
        $button.Enabled = $true
        $button.Text = "Check my IP"
    }
})

# 显示窗口
$form.ShowDialog()
