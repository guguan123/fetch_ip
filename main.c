#define _UNICODE
#include <windows.h>
#include <winhttp.h>
#include <commctrl.h>
#include <stdio.h>
#include <dwmapi.h>

#ifdef _MSC_VER
// Link libraries (MSVC only)
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "dwmapi.lib")
// Enable modern visual styles (Common Controls 6.0)
#pragma comment(linker,"\"/manifestdependency:type='win32' \
name='Microsoft.Windows.Common-Controls' version='6.0.0.0' \
processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#endif

// 控件ID定义 - 用于标识窗口中的不同控件
#define ID_BUTTON_FETCH 101    // "查询IP"按钮的ID
#define ID_DISPLAY_IP   102    // 显示IP的文本框ID（虽然这里用全局变量存储了）

// 获取IP成功
#define WM_IP_FETCH_SUCCESS (WM_USER + 1)
// 获取IP失败
#define WM_IP_FETCH_FAILED  (WM_USER + 2)

// 全局变量 - 存储窗口控件的句柄，方便在不同函数中访问
HWND ipDisplayBox;    // IP显示文本框的句柄
HWND checkIpButton;   // 查询按钮的句柄（新增，用于启用/禁用按钮）

/**
 * 使用WinHTTP库发送HTTPS请求获取IP地址
 * 
 * @return IP字符串指针，调用者需要 free() 它
 */
wchar_t* FetchIP() {
	// WinHTTP句柄变量声明
	HINTERNET hSession = NULL;   // 会话句柄 - 代表整个HTTP会话
	HINTERNET hConnect = NULL;   // 连接句柄 - 代表与特定服务器的连接
	HINTERNET hRequest = NULL;   // 请求句柄 - 代表具体的HTTP请求
	wchar_t* resultIp = NULL;

	/**
	 * 工作流程：Open(初始化) -> Connect(连接服务器) -> OpenRequest(创建请求) 
	 *          -> SendRequest(发送) -> ReceiveResponse(接收响应) -> ReadData(读取数据)
	 */

	// 初始化WinHTTP会话
	hSession = WinHttpOpen(L"WinHTTP", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, 
						   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);

	if (!hSession) return NULL;

	// 建立到服务器的连接
	hConnect = WinHttpConnect(hSession, L"neko.guguan.us.kg", INTERNET_DEFAULT_HTTPS_PORT, 0);
	if (!hConnect) {
		// 连接失败，关闭句柄并退出
		if (hSession) WinHttpCloseHandle(hSession);
		return NULL;
	}

	// 创建HTTP请求对象
	hRequest = WinHttpOpenRequest(hConnect, L"GET", L"/ip", NULL, 
								  WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 
								  WINHTTP_FLAG_SECURE);
	if (!hRequest) goto cleanup;

	BOOL success = FALSE;       // 操作结果标志，WinAPI常用BOOL类型
	// 发送HTTP请求
	success = WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
	if (!success) goto cleanup;

	// 接收服务器响应
	if (WinHttpReceiveResponse(hRequest, NULL)) {
		DWORD chunkSize = 0;         // 数据大小，DWORD是Windows定义的32位无符号整数
		DWORD totalSize = 0;         // 已累计获取的大小
		const DWORD MAX_SIZE = 4096; // 4KB 封顶上限
		char* responseBuffer = NULL; // 最终合并的原始数据
		DWORD downloadedSize = 0;    // 实际下载的字节数
		// 循环读取响应数据（处理大数据时分块读取）
		do {
			chunkSize = 0;
			// 查询可用数据大小
			if (!WinHttpQueryDataAvailable(hRequest, &chunkSize)) break;
			if (chunkSize == 0) break;  // 没有更多数据，结束循环

			// 检查是否超过上限
			if (totalSize + chunkSize > MAX_SIZE) chunkSize = MAX_SIZE - totalSize; // 截断剩余部分

			// 第一次分配用 malloc，后续扩容用 realloc
			char* newBuffer = (char*)realloc(responseBuffer, totalSize + chunkSize + 1);
			if (!newBuffer) {
				// 内存分配失败
				SetLastError(ERROR_NOT_ENOUGH_MEMORY);
				break;
			}
			responseBuffer = newBuffer;

			// 读取数据到缓冲区的末尾
			if (WinHttpReadData(hRequest, (LPVOID)(responseBuffer + totalSize), chunkSize, &downloadedSize)) totalSize += downloadedSize;

			if (totalSize >= MAX_SIZE) break; // 达到上限，收工
		} while (chunkSize > 0);  // 如果还有数据，继续循环

		if (responseBuffer) {
			// 确保字符串结尾
			responseBuffer[totalSize] = '\0';

			// 转换为宽字符返回
			resultIp = (wchar_t*)malloc((totalSize + 1) * sizeof(wchar_t));
			if (resultIp) MultiByteToWideChar(CP_UTF8, 0, responseBuffer, -1, resultIp, totalSize + 1);
			// 释放原始字节缓冲区
			free(responseBuffer);
		}
	}

cleanup:
	// 资源清理：按照创建顺序的逆序关闭句柄
	if (hRequest) WinHttpCloseHandle(hRequest);
	if (hConnect) WinHttpCloseHandle(hConnect);
	if (hSession) WinHttpCloseHandle(hSession);

	return resultIp; // 返回给调用者
}

// 线程函数，在后台跑 FetchIP
DWORD WINAPI FetchIpThread(LPVOID lpParam) {
	HWND hwnd = (HWND)lpParam;

	// 清空错误
	SetLastError(0);

	wchar_t* ip = FetchIP();

	if (ip) {
		// 成功了就把 IP 字符串指针塞进消息里发回去
		PostMessage(hwnd, WM_IP_FETCH_SUCCESS, (WPARAM)ip, 0);
	} else {
		// 失败了发错误消息
		DWORD err = GetLastError();
		PostMessage(hwnd, WM_IP_FETCH_FAILED, (WPARAM)err, 0);
	}
	return 0;
}

/**
 * 恢复按钮状态
 * @param hwnd       父窗口句柄
 * @param button     按钮句柄
 * @param text       要设置的新文本
 * 
 * @return 按钮句柄 / NULL
 */
HWND RestoreIpButton(HWND hwnd, const wchar_t* text) {
	// 恢复可用状态和文字
	EnableWindow(checkIpButton, TRUE);
	SetWindowText(checkIpButton, text);

	// 将按钮设为“默认按钮”
	SendMessage(checkIpButton, BM_SETSTYLE, BS_DEFPUSHBUTTON, TRUE);

	// 如果当前没有焦点，就把焦点还给按钮
    if (GetFocus() == NULL) {
		return SetFocus(checkIpButton);
	} else {
		return NULL;
	}
}

/**
 * 窗口消息处理函数（回调函数）
 * 
 * @param hwnd      窗口句柄
 * @param uMsg      消息类型
 * @param wParam    消息附加参数，含义取决于消息类型
 * @param lParam
 */
LRESULT CALLBACK WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
	switch (uMsg) {
		// 窗口正在创建
		case WM_CREATE: {
			// 创建按钮控件
			checkIpButton = CreateWindow(L"BUTTON", L"Check my IP",
			                             WS_VISIBLE | WS_CHILD | BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP,
			                             20, 20, 120, 40,
			                             hwnd, (HMENU)ID_BUTTON_FETCH,
			                             (HINSTANCE)GetWindowLongPtr(hwnd, GWLP_HINSTANCE), NULL);

			// 创建编辑框控件（文本显示框）
			ipDisplayBox = CreateWindowEx(WS_EX_CLIENTEDGE, L"EDIT", L"",
			                             WS_CHILD | WS_VISIBLE | ES_READONLY | ES_AUTOHSCROLL | WS_TABSTOP | WS_GROUP,
			                             20, 80, 240, 30,
			                             hwnd, (HMENU)ID_DISPLAY_IP, NULL, NULL);

			// 让按钮获得焦点
			SetFocus(checkIpButton);

			// 使用系统默认GUI字体
			HFONT hFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
			SendMessage(ipDisplayBox, WM_SETFONT, (WPARAM)hFont, TRUE);
			SendMessage(checkIpButton, WM_SETFONT, (WPARAM)hFont, TRUE);
			break;
		}

		// 用户与控件交互时产生（点击按钮、选择菜单等）
		case WM_COMMAND: {
			// 用户点击了"查询IP"按钮
			if (LOWORD(wParam) == ID_BUTTON_FETCH) {

				// 禁用按钮，防止用户重复点击导致多个并发请求
				EnableWindow(checkIpButton, FALSE);
				// 显示加载中
				SetWindowText(checkIpButton, L"Checking...");
				SetWindowText(ipDisplayBox, L"Loading...");

				// 启动异步线程
				HANDLE hThread = CreateThread(NULL, 0, FetchIpThread, (LPVOID)hwnd, 0, NULL);
				if (hThread) {
					// 释放句柄，线程继续运行
					CloseHandle(hThread);
				} else {
					// 创建线程失败
					SetWindowText(ipDisplayBox, L"Failed to create thread");
					RestoreIpButton(hwnd, L"Retry");
				}
			}
			break;
		}

		// 获取IP成功
		case WM_IP_FETCH_SUCCESS: {
			wchar_t* ip = (wchar_t*)wParam;
			SetWindowText(ipDisplayBox, ip);
			free(ip);

			RestoreIpButton(hwnd, L"Check my IP");
			break;
		}

		// 获取IP失败
		case WM_IP_FETCH_FAILED: {
			DWORD err = (DWORD)wParam;
			wchar_t buf[128];
			swprintf(buf, 128, L"Error: %lu", err);
			SetWindowText(ipDisplayBox, buf);

			RestoreIpButton(hwnd, L"Retry");
			break;
		}

		// 窗口即将被销毁（用户点击关闭按钮或Alt+F4）
		case WM_DESTROY: {
			// 发送WM_QUIT消息到消息队列，结束消息循环
			PostQuitMessage(0);
			return 0;  // 返回0表示消息已处理
		}
	}

	// 默认窗口处理函数
	return DefWindowProc(hwnd, uMsg, wParam, lParam);
}

/**
 * Windows GUI程序入口点（宽字符版本）
 * 
 * @param hInstance     应用程序实例句柄 - 标识这个程序在内存中的实例
 * @param hPrevInstance 16位Windows遗留，始终为NULL，现代Windows不使用
 * @param pCmdLine      命令行参数字符串（宽字符版本）
 * @param nCmdShow      窗口初始显示状态
 */
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, PWSTR pCmdLine, int nCmdShow) {
	// 初始化通用控件库（如按钮、编辑框等现代样式）
	InitCommonControls();

	// 定义窗口类名，用于注册和创建窗口
	const wchar_t CLASS_NAME[] = L"NekoIPWindowClass";

	// 定义窗口类的属性
	WNDCLASS wc = { 0 };  // {0}初始化所有成员为0，避免未定义行为
	wc.lpfnWndProc = WindowProc;      // 设置消息处理函数
	wc.hInstance = hInstance;         // 设置应用程序实例
	wc.lpszClassName = CLASS_NAME;    // 设置类名，用于CreateWindow时引用
	wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);  // 设置背景画刷（白色背景）
	wc.hCursor = LoadCursor(NULL, IDC_ARROW);       // 设置鼠标光标（标准箭头）

	// 向Windows注册窗口类
	RegisterClass(&wc);

	// 创建应用程序主窗口
	HWND hwnd = CreateWindowEx(0, CLASS_NAME, L"IP Fetcher", 
	                           WS_OVERLAPPEDWINDOW,
	                           CW_USEDEFAULT, CW_USEDEFAULT, 300, 180, 
	                           NULL, NULL, hInstance, NULL);

	// 窗口创建失败
	if (hwnd == NULL) return 0;

	// 读注册表获取当前个性化样式
	HKEY keyPersonalize;
	if (RegOpenKeyExW(HKEY_CURRENT_USER, 
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 
                      0, KEY_READ, &keyPersonalize) == ERROR_SUCCESS)
	{
		DWORD personalizeValue;
		DWORD personalizeValueSize = sizeof(personalizeValue);
		RegQueryValueExW(keyPersonalize, L"AppsUseLightTheme", NULL, NULL, (LPBYTE)&personalizeValue, &personalizeValueSize);
		RegCloseKey(keyPersonalize);
		if (personalizeValue == 0) {  // 0 = 深色
			BOOL darkThemes = TRUE;
			DwmSetWindowAttribute(hwnd, 20, &darkThemes, sizeof(darkThemes));   // 20 = DWMWA_USE_IMMERSIVE_DARK_MODE
		}
	}

	// 显示窗口，nCmdShow参数控制窗口初始状态（正常显示、最小化、最大化等）
	ShowWindow(hwnd, nCmdShow);

	// 消息循环
	// MSG结构体存储消息信息
	MSG msg = { 0 };

	// 从消息队列获取消息
	while (GetMessage(&msg, NULL, 0, 0)) {
		if (!IsDialogMessage(hwnd, &msg)) {
			TranslateMessage(&msg);
			DispatchMessage(&msg);
		}
	}

	// msg.wParam包含PostQuitMessage传递的退出代码，通常返回0表示正常退出
	return (int)msg.wParam;
}
