Add-Type -AssemblyName System.Windows.Forms, System.Drawing

# ����������
$form = New-Object System.Windows.Forms.Form
$form.Text = "IP Fetcher"
$form.Size = New-Object System.Drawing.Size(300, 180)
$form.StartPosition = "CenterScreen"
$form.FormBorderStyle = "FixedSingle"
$form.MaximizeBox = $false

# ������ť
$button = New-Object System.Windows.Forms.Button
$button.Location = New-Object System.Drawing.Point(20, 20)
$button.Size = New-Object System.Drawing.Size(120, 40)
$button.Text = "Check my IP"

# ������ʾ��
$edit = New-Object System.Windows.Forms.TextBox
$edit.Location = New-Object System.Drawing.Point(20, 80)
$edit.Size = New-Object System.Drawing.Size(240, 30)
$edit.ReadOnly = $true

$form.Controls.AddRange(@($button, $edit))

# ��ť����߼�
$button.Add_Click({
	$button.Enabled = $false
	$button.Text = "Checking..."
	$edit.Text = "Loading..."
	try {
		$ip = Invoke-RestMethod -Uri "https://neko.631481.xyz/ip" -TimeoutSec 5
		$edit.Text = $ip.ToString().Trim()
	} catch {
		$edit.Text = "Error: " + $_.Exception.Message
	} finally {
		$button.Enabled = $true
		$button.Text = "Check my IP"
	}
})

# ��ʾ����
$form.ShowDialog()
