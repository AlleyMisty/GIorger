#include <windows.h>
#include <cstdio>
typedef HWND (*CreateFn)(HWND,int,int,int,int);
typedef void (*DestroyFn)(HWND);
LRESULT CALLBACK WndProc(HWND h,UINT m,WPARAM w,LPARAM l){return DefWindowProcW(h,m,w,l);} 
int main(){
  HMODULE mod=LoadLibraryW(L"E:\\code\\dsh\\unlockfps-stealth\\dist\\unlockfps_panel.dll");
  if(!mod){printf("LoadLibrary failed %lu\n",GetLastError());return 1;}
  auto create=(CreateFn)GetProcAddress(mod,"UfPanelCreate");
  auto destroy=(DestroyFn)GetProcAddress(mod,"UfPanelDestroy");
  WNDCLASSEXW wc{sizeof(wc)}; wc.lpfnWndProc=WndProc; wc.hInstance=GetModuleHandleW(nullptr); wc.lpszClassName=L"PanelHostTest"; RegisterClassExW(&wc);
  HWND host=CreateWindowExW(0,L"PanelHostTest",L"host",WS_OVERLAPPEDWINDOW|WS_VISIBLE,100,100,720,820,nullptr,nullptr,wc.hInstance,nullptr);
  HWND panel=create?create(host,20,20,660,760):nullptr;
  printf("host=%p panel=%p parent=%p visible=%d\n",host,panel,panel?GetParent(panel):nullptr,panel?IsWindowVisible(panel):0);
  MSG msg{}; DWORD end=GetTickCount()+600;
  while(GetTickCount()<end){ while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);} Sleep(20);} 
  if(panel && destroy) destroy(panel);
  DestroyWindow(host);
  return panel?0:2;
}
