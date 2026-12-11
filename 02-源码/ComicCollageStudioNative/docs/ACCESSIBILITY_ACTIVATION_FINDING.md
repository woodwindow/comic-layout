# 无障碍与自动化操控：现状与未决问题

对象：ComicCollageStudioNative.exe (delivered portable-x64)

## 结论（先看这里）

Reported as a suspected accessibility defect, not a confirmed one. What IS established: the accessibility tree is complete and keyboard activation works for ordinary controls; it does not complete for controls that ask the host to open a modal folder or file dialog, reproducibly, while the process stays responsive. The end-to-end data-loaded screenshots for this round were therefore produced with the product's own pickers answered by pointer input; every other interaction in that run used control names.

## 逐项观察

| 方式 | 结果 | 说明 |
| --- | --- | --- |
| UIA tree read | pass | The WebView2 page is fully published to accessibility: the eight workspace buttons carry names '01 排序命名' … '08 封面生成', and page headers, primary actions, form fields and status text all have names and rectangles. |
| keyboard SPACE on a pure-UI control (theme toggle) | pass | Posting WM_KEYDOWN/WM_KEYUP to WebView2's Chrome_RenderWidgetHostHWND child activates the focused control; the label changes 深色主题 → 浅色主题. |
| UIA InvokePattern on a pure-UI control | pass | Activation succeeds; the same theme label flips. |
| UIA InvokePattern on a host-dialog control (选择原稿目录) | fail | Page reaches '正在打开文件夹选择…' and never recovers. InvokePattern is a blocking cross-process automation call, so the host's UI thread is occupied servicing it while the deferred dialog task waits for the same thread. |
| keyboard SPACE on a host-dialog control (5 consecutive runs) | fail 5/5 | Each run reached the stall status and produced NO dialog window for the process (top-level window count stayed 1). Repeated deterministically. |
| IsHungAppWindow + SendMessageTimeout(WM_NULL) | not hung | After the stall the window reports hung=False and answers WM_NULL within 1.5 s on every check for 6 s. So the pump is alive; it is not a classic deadlock, and the answer to the page simply never arrives. |
| pointer click on the same control (control experiment) | pass once / not reproducible | One measurement opened the real picker titled 选择图片文件夹 within ~1 s. Later runs with a UIA-derived centre did not, and a cursor-position check showed the cursor landing on the wrong point when the driving process was not DPI aware. The feature works; the activation path plus this session's focus/DPI behaviour are not separated cleanly. |

## 疑似原因

The host defers modal dialogs by posting WM_APP+2 and opening the dialog from the window procedure (deliberate: a nested modal loop inside WebMessageReceived would re-enter the WebView2 controller). Both failing paths keep WebView2's dispatch on the stack, so the posted task appears never to run, while the pump still services WM_NULL.

## 尚未确认的关键点

Whether the deferred task runs and the dialog creation fails, or the task never runs at all. Answering it needs instrumentation inside the host (a counter or a log line at post_deferred and at dialog creation), which was not added because a speculative change to dialog plumbing must not ship unverified.

## 影响

Keyboard-only and screen-reader operation of every folder/file picker in all eight workspaces. Pointer use is unaffected.

## 建议的下一步

Reproduce manually with the keyboard in an interactive session; instrument post_deferred/drain to count attempts; then, if confirmed, move dialog completion off the WebView2 callback path (for example a dedicated dialog thread, or an explicit 'open dialog' request the page sends after its own handler returns).

## 方法学备注（避免重复踩坑）

A missed click and a stalled activation look identical from the outside (nothing happens). Any future automation must (a) declare per-monitor-v2 DPI awareness in the driving process, and (b) confirm where the cursor landed and which window was under it, before concluding that a control failed to activate.

## 机器可读记录

```json
{
  "target": "ComicCollageStudioNative.exe (delivered portable-x64)",
  "question": "Can the eight workspaces be driven without synthesised mouse input?",
  "answer": "Partly. Activation of host-dialog controls is the blocker.",
  "observations": [
    {
      "method": "UIA tree read",
      "result": "pass",
      "detail": "The WebView2 page is fully published to accessibility: the eight workspace buttons carry names '01 排序命名' … '08 封面生成', and page headers, primary actions, form fields and status text all have names and rectangles."
    },
    {
      "method": "keyboard SPACE on a pure-UI control (theme toggle)",
      "result": "pass",
      "detail": "Posting WM_KEYDOWN/WM_KEYUP to WebView2's Chrome_RenderWidgetHostHWND child activates the focused control; the label changes 深色主题 → 浅色主题."
    },
    {
      "method": "UIA InvokePattern on a pure-UI control",
      "result": "pass",
      "detail": "Activation succeeds; the same theme label flips."
    },
    {
      "method": "UIA InvokePattern on a host-dialog control (选择原稿目录)",
      "result": "fail",
      "detail": "Page reaches '正在打开文件夹选择…' and never recovers. InvokePattern is a blocking cross-process automation call, so the host's UI thread is occupied servicing it while the deferred dialog task waits for the same thread."
    },
    {
      "method": "keyboard SPACE on a host-dialog control (5 consecutive runs)",
      "result": "fail 5/5",
      "detail": "Each run reached the stall status and produced NO dialog window for the process (top-level window count stayed 1). Repeated deterministically."
    },
    {
      "method": "IsHungAppWindow + SendMessageTimeout(WM_NULL)",
      "result": "not hung",
      "detail": "After the stall the window reports hung=False and answers WM_NULL within 1.5 s on every check for 6 s. So the pump is alive; it is not a classic deadlock, and the answer to the page simply never arrives."
    },
    {
      "method": "pointer click on the same control (control experiment)",
      "result": "pass once / not reproducible",
      "detail": "One measurement opened the real picker titled 选择图片文件夹 within ~1 s. Later runs with a UIA-derived centre did not, and a cursor-position check showed the cursor landing on the wrong point when the driving process was not DPI aware. The feature works; the activation path plus this session's focus/DPI behaviour are not separated cleanly."
    }
  ],
  "conclusion": "Reported as a suspected accessibility defect, not a confirmed one. What IS established: the accessibility tree is complete and keyboard activation works for ordinary controls; it does not complete for controls that ask the host to open a modal folder or file dialog, reproducibly, while the process stays responsive. The end-to-end data-loaded screenshots for this round were therefore produced with the product's own pickers answered by pointer input; every other interaction in that run used control names.",
  "suspected_cause": "The host defers modal dialogs by posting WM_APP+2 and opening the dialog from the window procedure (deliberate: a nested modal loop inside WebMessageReceived would re-enter the WebView2 controller). Both failing paths keep WebView2's dispatch on the stack, so the posted task appears never to run, while the pump still services WM_NULL.",
  "open_question": "Whether the deferred task runs and the dialog creation fails, or the task never runs at all. Answering it needs instrumentation inside the host (a counter or a log line at post_deferred and at dialog creation), which was not added because a speculative change to dialog plumbing must not ship unverified.",
  "next_step": "Reproduce manually with the keyboard in an interactive session; instrument post_deferred/drain to count attempts; then, if confirmed, move dialog completion off the WebView2 callback path (for example a dedicated dialog thread, or an explicit 'open dialog' request the page sends after its own handler returns).",
  "impact": "Keyboard-only and screen-reader operation of every folder/file picker in all eight workspaces. Pointer use is unaffected.",
  "methodological_note": "A missed click and a stalled activation look identical from the outside (nothing happens). Any future automation must (a) declare per-monitor-v2 DPI awareness in the driving process, and (b) confirm where the cursor landed and which window was under it, before concluding that a control failed to activate."
}
```
