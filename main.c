#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
#include <strsafe.h>
#include <wininet.h>
#include <commctrl.h>
#include <dwmapi.h>

// 控件ID与自定义异步完成消息定义
#define ID_BUTTON_FETCH  IDOK          // "查询IP"按钮的ID
#define ID_DISPLAY_IP    102           // 显示IP的文本框ID
#define WM_IP_FETCH_DONE (WM_APP + 1)  // 异步请求完成消息

#define BUFFER_LEN       128

// 异步 GET 请求状态机阶段
typedef enum {
	REQ_STATE_SEND_REQ = 0,       // 发送请求阶段：调用 HttpSendRequestW 发起请求；若返回 ERROR_IO_PENDING，则等回调完成后切入接收阶段
	REQ_STATE_RESPONSE_RECV_DATA, // 接收响应阶段：调用 InternetReadFile 读取响应体到 OutputBuffer
	REQ_STATE_COMPLETE            // 完成阶段：响应数据读取完毕，准备关闭句柄并通知主线程更新界面
} REQ_STATE;

// 单次异步请求上下文
typedef struct _REQUEST_CONTEXT {
	HWND hwnd;
	HINTERNET SessionHandle;
	HINTERNET RequestHandle;
	HINTERNET ConnectHandle;

	REQ_STATE State;
	DWORD Error;
	DWORD StatusCode;

	char OutputBuffer[BUFFER_LEN];
	DWORD DownloadedBytes;

	BOOL NotifiedUi;
	LONG Closing;
} REQUEST_CONTEXT, *PREQUEST_CONTEXT;

// 全局变量 - 窗口控件句柄与请求上下文
HWND ipDisplayBox,  // IP显示文本框的句柄
     checkIpButton; // 查询按钮的句柄

#ifdef DBG
void DebugLogW(const wchar_t *fmt, ...) {
	wchar_t buf[512];
	va_list args;
	va_start(args, fmt);
	StringCchVPrintfW(buf, ARRAYSIZE(buf), fmt, args);
	va_end(args);
	OutputDebugStringW(buf);
}
#define DBG_LOG(fmt, ...) DebugLogW((fmt), ##__VA_ARGS__)
#else
#define DBG_LOG(fmt, ...) ((void)0)
#endif

typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND hwnd);
typedef BOOL (WINAPI *PFN_SystemParametersInfoForDpi)(UINT uiAction, UINT uiParam, PVOID pvParam, UINT fWinIni, UINT dpi);

/**
 * 恢复按钮状态
 *
 * @param text 要设置的新文本
 * @return 按钮句柄 / NULL
 */
HWND RestoreIpButton(const wchar_t* text) {
	// 恢复可用状态和文字
	EnableWindow(checkIpButton, TRUE);
	SetWindowTextW(checkIpButton, text);

	// 如果当前没有焦点，就把焦点还给按钮
	if (GetFocus() == NULL) return SetFocus(checkIpButton);
	return NULL;
}

/**
 * 清理 RequestHandle 和 ConnectHandle
 * 
 * @param ReqContext Pointer to request context structure
 */
void CleanUpRequestContext(__inout_opt PREQUEST_CONTEXT ReqContext) {
	HINTERNET h = (HINTERNET)InterlockedExchangePointer((PVOID*)&ReqContext->RequestHandle, NULL);
	if (h) InternetCloseHandle(h);
	h = (HINTERNET)InterlockedExchangePointer((PVOID*)&ReqContext->ConnectHandle, NULL);
	if (h) InternetCloseHandle(h);
}

/**
 * 异步读取响应体
 *
 * @param ReqContext
 * @return GetLastError()
 */
DWORD RecvResponseData(__inout PREQUEST_CONTEXT ReqContext) {
read_loop:
	if (InterlockedCompareExchange(&ReqContext->Closing, 0, 0) != 0 || ReqContext->RequestHandle == NULL) return ERROR_OPERATION_ABORTED;
	if (ReqContext->DownloadedBytes >= BUFFER_LEN - 1) {
		ReqContext->State = REQ_STATE_COMPLETE;
		return ERROR_SUCCESS;
	}

	DWORD BytesRead;
	BOOL Success = InternetReadFile(
		ReqContext->RequestHandle,
		ReqContext->OutputBuffer + ReqContext->DownloadedBytes,
		BUFFER_LEN - 1 - ReqContext->DownloadedBytes,
		&BytesRead
	);

	if (Success) {
		ReqContext->DownloadedBytes += BytesRead;
		if (BytesRead == 0 || ReqContext->DownloadedBytes >= BUFFER_LEN - 1) {
			ReqContext->State = REQ_STATE_COMPLETE;
			return ERROR_SUCCESS;
		} else {
			goto read_loop;
		}
	}
	return GetLastError();
}

/**
 * 核心异步状态机驱动函数
 *
 * @param ReqContext 指向请求上下文结构的指针
 * @param Error 上一次异步调用返回的错误
 */
VOID ProcessRequest(__inout PREQUEST_CONTEXT ReqContext, __in DWORD Error) {
	if (InterlockedCompareExchange(&ReqContext->Closing, 0, 0) != 0) return;

	if (Error == ERROR_SUCCESS && ReqContext->State != REQ_STATE_COMPLETE) {
		switch (ReqContext->State) {
			case REQ_STATE_SEND_REQ:
				// 发送请求
				if (ReqContext->RequestHandle) {
					if (HttpSendRequestW(ReqContext->RequestHandle, NULL, 0, NULL, 0)) {
						// 同步发送成功时，直接触发一次读取
						Error = RecvResponseData(ReqContext);
					} else {
						Error = GetLastError();
					}
					if (ReqContext->State < REQ_STATE_RESPONSE_RECV_DATA) ReqContext->State = REQ_STATE_RESPONSE_RECV_DATA;
				} else {
					Error = ERROR_OPERATION_ABORTED;
				}
				break;

			case REQ_STATE_RESPONSE_RECV_DATA:
				// 读取响应
				Error = RecvResponseData(ReqContext);
				break;

			default:
				Error = ERROR_INVALID_STATE;
				break;
		}
	}

	// 还在等异步回调或已进入关闭流程
	if (Error == ERROR_IO_PENDING || InterlockedCompareExchange(&ReqContext->Closing, 0, 0) != 0) return;

	// 在关闭句柄前读取 HTTP 状态码
	if (Error == ERROR_SUCCESS && ReqContext->State == REQ_STATE_COMPLETE && ReqContext->RequestHandle) {
		DWORD size = sizeof(ReqContext->StatusCode);
		HttpQueryInfoW(ReqContext->RequestHandle, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &ReqContext->StatusCode, &size, NULL);
	}

	// 请求完成或出错：原子取出并关闭请求和连接句柄
	CleanUpRequestContext(ReqContext);

	// 通知主线程更新界面
	if (InterlockedCompareExchange(&ReqContext->Closing, 0, 0) == 0 && ReqContext->NotifiedUi != TRUE) {
		ReqContext->NotifiedUi = TRUE;
		ReqContext->Error = Error;
		PostMessageW(ReqContext->hwnd, WM_IP_FETCH_DONE, 0, (LPARAM)ReqContext);
	}
}

/**
 * WinINet 异步状态回调函数
 * 
 * @param hInternet 调用回调函数的句柄。
 * @param dwContext 指向应用程序定义上下文的指针。
 * @param dwInternetStatus 指示调用回调原因的状态码。
 * @param lpvStatusInformation 指向保存回调特定数据的缓冲区的指针。
 * @param dwStatusInformationLength 指定 lpvStatusInformation 缓冲区的大小。
 */
void CALLBACK CallBack(
    __in HINTERNET hInternet,
    __in DWORD_PTR dwContext,
    __in DWORD dwInternetStatus,
    __in_bcount(dwStatusInformationLength) LPVOID lpvStatusInformation,
    __in DWORD dwStatusInformationLength
) {
	UNREFERENCED_PARAMETER(hInternet);
	UNREFERENCED_PARAMETER(dwStatusInformationLength);

	PREQUEST_CONTEXT ReqContext = (PREQUEST_CONTEXT)dwContext;
	if (InterlockedCompareExchange(&ReqContext->Closing, 0, 0) != 0) return;

	switch (dwInternetStatus) {
		case INTERNET_STATUS_REQUEST_COMPLETE: {
			LPINTERNET_ASYNC_RESULT AsyncResult = (LPINTERNET_ASYNC_RESULT)lpvStatusInformation;
			DWORD Error = AsyncResult ? AsyncResult->dwError : ERROR_GEN_FAILURE;

			// 读取响应阶段
			ProcessRequest(ReqContext, Error);
			break;
		}

		default:
			break;
	}
}

/**
 * 创建并启动一次异步 IP 查询
 */
DWORD FetchIP(PREQUEST_CONTEXT ReqContext) {
	if (ReqContext == NULL) return ERROR_INVALID_PARAMETER;
	if (ReqContext->SessionHandle == NULL) return ERROR_INVALID_HANDLE;
	if (InterlockedCompareExchange(&ReqContext->Closing, 0, 0) != 0) return ERROR_OPERATION_ABORTED;

	ReqContext->State = REQ_STATE_SEND_REQ;
	ReqContext->Error = ERROR_SUCCESS;
	ReqContext->StatusCode = FALSE;
	ReqContext->DownloadedBytes = 0;
	ReqContext->OutputBuffer[0] = '\0';
	ReqContext->NotifiedUi = FALSE;

	// 建立连接对象（传入 ReqContext 作为异步回调上下文）
	ReqContext->ConnectHandle = InternetConnectW(
		ReqContext->SessionHandle,
		L"neko.631481.xyz",
		INTERNET_DEFAULT_HTTPS_PORT,
		NULL,
		NULL,
		INTERNET_SERVICE_HTTP,
		0,
		(DWORD_PTR)ReqContext
	);
	if (ReqContext->ConnectHandle == NULL) return GetLastError();

	// 创建 HTTPS GET 请求对象
	ReqContext->RequestHandle = HttpOpenRequestW(
		ReqContext->ConnectHandle,
		L"GET",
		L"/ip",
		NULL,
		NULL,
		NULL,
		INTERNET_FLAG_SECURE | INTERNET_FLAG_NO_CACHE_WRITE,
		(DWORD_PTR)ReqContext
	);
	if (ReqContext->RequestHandle == NULL) {
		DWORD Error = GetLastError();
		HINTERNET ConnectHandle = (HINTERNET)InterlockedExchangePointer((PVOID*)&ReqContext->ConnectHandle, NULL);
		if (ConnectHandle) InternetCloseHandle(ConnectHandle);
		return Error;
	}

	// 启动状态机（内部若返回 ERROR_IO_PENDING，将由 CallBack 继续推进）
	ProcessRequest(ReqContext, ERROR_SUCCESS);
	return ERROR_SUCCESS;
}

// 统一按当前 DPI 调整主窗口内部控件位置与字体
void ApplyDpiLayout(UINT dpi, HFONT *hUiFont) {
	NONCLIENTMETRICSW ncm;
	ZeroMemory(&ncm, sizeof(ncm));
	ncm.cbSize = sizeof(ncm);
	HFONT newFont = NULL;
	PFN_SystemParametersInfoForDpi SystemParametersInfoForDpi = (PFN_SystemParametersInfoForDpi)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SystemParametersInfoForDpi");

	// 优先读取当前 DPI 对应的系统消息字体
	if (SystemParametersInfoForDpi && SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi)) {
		newFont = CreateFontIndirectW(&ncm.lfMessageFont);
	} else if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
		// 退回读当前系统字体，再按 dpi / systemDpi 等比缩放 lfHeight
		HDC hdc = GetDC(NULL);
		UINT systemDpi = 96;
		if (hdc) {
			systemDpi = (UINT)GetDeviceCaps(hdc, LOGPIXELSY);
			ReleaseDC(NULL, hdc);
		}

		if (ncm.lfMessageFont.lfHeight) ncm.lfMessageFont.lfHeight = MulDiv(ncm.lfMessageFont.lfHeight, dpi, (int)systemDpi);
		newFont = CreateFontIndirectW(&ncm.lfMessageFont);
	} if (newFont == NULL) {
		// 如果失败则回退到Segoe UI按 9pt 计算
		newFont = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
		                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		                      CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
	}

	if (newFont) {
		if (checkIpButton) SendMessageW(checkIpButton, WM_SETFONT, (WPARAM)newFont, TRUE);
		if (ipDisplayBox)  SendMessageW(ipDisplayBox, WM_SETFONT, (WPARAM)newFont, TRUE);
		if (*hUiFont) DeleteObject(*hUiFont);
		*hUiFont = newFont;
	}

	// 按 96 DPI 基准坐标等比缩放控件位置与大小
	if (checkIpButton) SetWindowPos(checkIpButton, NULL,
		                            MulDiv(20, dpi, 96), MulDiv(20, dpi, 96),
		                            MulDiv(120, dpi, 96), MulDiv(40, dpi, 96),
		                            SWP_NOZORDER | SWP_NOACTIVATE);

	if (ipDisplayBox) SetWindowPos(ipDisplayBox, NULL,
		                           MulDiv(20, dpi, 96), MulDiv(80, dpi, 96),
		                           MulDiv(240, dpi, 96), MulDiv(30, dpi, 96),
		                           SWP_NOZORDER | SWP_NOACTIVATE);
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
	static HFONT hUiFont = NULL;
	static REQUEST_CONTEXT ReqContext = { 0 };

	switch (uMsg) {
		// 窗口正在创建
		case WM_CREATE: {
			UINT dpi = 96;
			PFN_GetDpiForWindow GetDpiForWindow = (PFN_GetDpiForWindow)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
			if (GetDpiForWindow) {
				dpi = GetDpiForWindow(hwnd);
			} else {
				HDC hdc = GetDC(hwnd);
				if (hdc) {
					dpi = (UINT)GetDeviceCaps(hdc, LOGPIXELSY);
					ReleaseDC(hwnd, hdc);
				}
			}

			// 创建按钮控件（先用缩放后的尺寸创建）
			checkIpButton = CreateWindowExW(0, L"BUTTON", L"Check my IP",
			                                WS_VISIBLE | WS_CHILD | BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP,
			                                20, 20, 120, 40,
			                                hwnd, (HMENU)ID_BUTTON_FETCH,
			                                (HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE), NULL);

			// 创建编辑框控件（文本显示框）
			ipDisplayBox = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
			                               WS_CHILD | WS_VISIBLE | ES_READONLY | ES_AUTOHSCROLL | WS_TABSTOP | WS_GROUP,
			                               20, 80, 240, 30,
			                               hwnd, (HMENU)ID_DISPLAY_IP, NULL, NULL);

			// 应用 DPI 字体与布局
			ApplyDpiLayout(dpi, &hUiFont);

			// 让按钮获得焦点
			SetFocus(checkIpButton);

			ReqContext.hwnd = hwnd;

			// 创建 WinINet 会话句柄并指定异步模式
			ReqContext.SessionHandle = InternetOpenW(L"WinInet HTTP", INTERNET_OPEN_TYPE_PRECONFIG,
			                                         NULL, NULL, INTERNET_FLAG_ASYNC);
			if (ReqContext.SessionHandle == NULL) {
				wchar_t buf[32];
				StringCchPrintfW(buf, ARRAYSIZE(buf), L"Init Error: %lu", GetLastError());
				SetWindowTextW(ipDisplayBox, buf);
				EnableWindow(checkIpButton, FALSE);
				break;
			}

			// 将句柄的状态回调设置为 Callback 函数
			if (InternetSetStatusCallbackW(ReqContext.SessionHandle, (INTERNET_STATUS_CALLBACK)CallBack) == INTERNET_INVALID_STATUS_CALLBACK) {
				SetWindowTextW(ipDisplayBox, L"InternetSetStatusCallback: INTERNET_INVALID_STATUS_CALLBACK");
				EnableWindow(checkIpButton, FALSE);
			}

			break;
		}

		// DPI 发生变化（跨屏拖动或系统缩放倍率调整）
		case WM_DPICHANGED: {
			RECT* const prcNewWindow = (RECT*)lParam;
			SetWindowPos(hwnd, NULL,
			             prcNewWindow->left,
			             prcNewWindow->top,
			             prcNewWindow->right - prcNewWindow->left,
			             prcNewWindow->bottom - prcNewWindow->top,
			             SWP_NOZORDER | SWP_NOACTIVATE);
			ApplyDpiLayout(HIWORD(wParam), &hUiFont);
			return 0;
		}

		// 用户与控件交互
		case WM_COMMAND:
			// 用户点击了"查询IP"按钮
			if (LOWORD(wParam) == ID_BUTTON_FETCH) {

				// 禁用按钮，防止用户重复点击导致多个并发请求
				EnableWindow(checkIpButton, FALSE);
				// 显示加载中
				SetWindowTextW(checkIpButton, L"Checking...");
				SetWindowTextW(ipDisplayBox, L"Loading...");

				DWORD Error = FetchIP(&ReqContext);
				if (Error != ERROR_SUCCESS) {
					wchar_t buf[32];
					StringCchPrintfW(buf, ARRAYSIZE(buf), L"Error: %lu", Error);
					SetWindowTextW(ipDisplayBox, buf);
					RestoreIpButton(L"Retry");
				}
			}
			break;

		// 获取到响应，更新UI
		case WM_IP_FETCH_DONE:
			if (ReqContext.StatusCode >= 200 && ReqContext.StatusCode < 300) {
				ReqContext.OutputBuffer[ReqContext.DownloadedBytes] = '\0';

				// 去掉末尾可能存在的换行符和空白
				while (ReqContext.DownloadedBytes > 0 &&
				       (ReqContext.OutputBuffer[ReqContext.DownloadedBytes - 1] == '\r' ||
				        ReqContext.OutputBuffer[ReqContext.DownloadedBytes - 1] == '\n')) {
					ReqContext.DownloadedBytes--;
					ReqContext.OutputBuffer[ReqContext.DownloadedBytes] = '\0';
				}

				wchar_t* WideIp = NULL;
				int WideLen = MultiByteToWideChar(CP_UTF8, 0, ReqContext.OutputBuffer, -1, NULL, 0);
				if (WideLen > 0) {
					WideIp = (wchar_t*)malloc((size_t)WideLen * sizeof(wchar_t));
					if (WideIp) {
						MultiByteToWideChar(CP_UTF8, 0, ReqContext.OutputBuffer, -1, WideIp, WideLen);
						SetWindowTextW(ipDisplayBox, WideIp);
						free(WideIp);
						RestoreIpButton(L"Check my IP");
					} else {
						SetWindowTextW(ipDisplayBox, L"Error: ERROR_NOT_ENOUGH_MEMORY");
						RestoreIpButton(L"Retry");
					}
				} else {
					wchar_t buf[32];
					StringCchPrintfW(buf, ARRAYSIZE(buf), L"Decode Error: %lu", GetLastError());
					SetWindowTextW(ipDisplayBox, buf);
					RestoreIpButton(L"Retry");
				}
			} else if (ReqContext.StatusCode) {
				wchar_t buf[32];
				StringCchPrintfW(buf, ARRAYSIZE(buf), L"HTTP Error: %lu", ReqContext.StatusCode);
				SetWindowTextW(ipDisplayBox, buf);
				RestoreIpButton(L"Retry");
			} else {
				wchar_t buf[32];
				StringCchPrintfW(buf, ARRAYSIZE(buf), L"Error: %lu", ReqContext.Error);
				SetWindowTextW(ipDisplayBox, buf);
				RestoreIpButton(L"Retry");
			}
			return 0;

		// 窗口销毁
		case WM_DESTROY:
			// 将 Closing 置位 1
			InterlockedExchange(&ReqContext.Closing, 1);

			// 关闭回调
			if (ReqContext.SessionHandle) InternetSetStatusCallbackW(ReqContext.SessionHandle, NULL);
			// 释放请求上下文内存
			CleanUpRequestContext(&ReqContext);
			if (ReqContext.SessionHandle) {
				InternetCloseHandle(ReqContext.SessionHandle);
				ReqContext.SessionHandle = NULL;
			}
			if (hUiFont) {
				DeleteObject(hUiFont);
				hUiFont = NULL;
			}

			// 发送WM_QUIT消息到消息队列，结束消息循环
			PostQuitMessage(0);
			return 0;  // 返回0表示消息已处理
	}

	// 默认窗口处理函数
	return DefWindowProcW(hwnd, uMsg, wParam, lParam);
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
	UNREFERENCED_PARAMETER(hPrevInstance);
	UNREFERENCED_PARAMETER(pCmdLine);

	// 初始化通用控件库
	INITCOMMONCONTROLSEX InitCtrls = { sizeof(InitCtrls), ICC_STANDARD_CLASSES };
	InitCommonControlsEx(&InitCtrls);

	// 定义窗口类的属性
	WNDCLASSW wc = { 0 };                            // 初始化所有成员为0
	wc.lpfnWndProc   = WindowProc;                   // 设置消息处理函数
	wc.hInstance     = hInstance;                    // 设置应用程序实例
	wc.lpszClassName = L"NekoIPWindowClass";         // 设置类名，用于CreateWindow时引用
	wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);   // 设置背景画刷（白色背景）
	wc.hCursor       = LoadCursorW(NULL, IDC_ARROW); // 设置鼠标光标（标准箭头）

	// 向Windows注册窗口类
	RegisterClassW(&wc);

	// 创建应用程序主窗口
	HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"IP Fetcher",
	                            WS_OVERLAPPEDWINDOW,
	                            CW_USEDEFAULT, CW_USEDEFAULT, 300, 180,
	                            NULL, NULL, hInstance, NULL);

	if (hwnd) {
		// 获取系统 DPI
		PFN_GetDpiForWindow GetDpiForWindow = (PFN_GetDpiForWindow)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
		UINT dpi = 96;
		if (GetDpiForWindow) {
			dpi = GetDpiForWindow(hwnd);
		} else {
			// 按主屏 DPI 缩放初始窗口大小
			HDC hdc = GetDC(NULL);
			if (hdc) {
				dpi = (UINT)GetDeviceCaps(hdc, LOGPIXELSX);
				ReleaseDC(NULL, hdc);
			}
		}

		// 设置显示缩放
		SetWindowPos(hwnd, NULL,
		             0, 0,
		             MulDiv(300, dpi, 96), MulDiv(180, dpi, 96),
		             SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
	} else {
		// 窗口创建失败
		return 1;
	}

	// 读注册表获取当前个性化样式
	HKEY keyPersonalize;
	if (RegOpenKeyExW(HKEY_CURRENT_USER,
	                  L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
	                  0, KEY_READ, &keyPersonalize) == ERROR_SUCCESS)
	{
		DWORD personalizeValue = 1;
		DWORD personalizeValueSize = sizeof(personalizeValue);
		RegQueryValueExW(keyPersonalize, L"AppsUseLightTheme", NULL, NULL, (LPBYTE)&personalizeValue, &personalizeValueSize);
		RegCloseKey(keyPersonalize);
		if (personalizeValue == 0) {
			// 设置成深色
			BOOL darkThemes = TRUE;
			DwmSetWindowAttribute(hwnd, 20, &darkThemes, sizeof(darkThemes));   // 20 = DWMWA_USE_IMMERSIVE_DARK_MODE
		}
	}

	// 显示窗口，nCmdShow参数控制窗口初始状态（正常显示、最小化、最大化等）
	ShowWindow(hwnd, nCmdShow);

	// Run the message loop.
	MSG msg = { 0 };
	while (GetMessageW(&msg, NULL, 0, 0) > 0) {
		if (!IsDialogMessageW(hwnd, &msg)) {
			TranslateMessage(&msg);
			DispatchMessageW(&msg);
		}
	}

	// msg.wParam包含PostQuitMessage传递的退出代码，通常返回0表示正常退出
	return (int)msg.wParam;
}
