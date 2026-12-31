<p align="center">
  <img src="https://console.invo.network/assets/logo-e0324218.svg" alt="INVO logo" width="200"/>
</p>

<h1 align="center">INVO Network SDK for Unreal Engine</h1>

<p align="center">
  <strong>One virtual currency players buy once and spend across every INVO game.</strong>
</p>

<p align="center">
  <a href="#installation">Installation</a> •
  <a href="#quick-start">Quick Start</a> •
  <a href="#phone-approval">Phone Approval</a> •
  <a href="#api-reference">API Reference</a> •
  <a href="#support">Support</a>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Unreal%20Engine-5.8-blue" alt="Unreal Engine 5.8"/>
  <img src="https://img.shields.io/badge/Platforms-Windows%20%7C%20Android%20%7C%20iOS-brightgreen" alt="Platforms"/>
  <img src="https://img.shields.io/badge/Version-2.1.2-orange" alt="Version 2.1.2"/>
</p>

---

## Overview

<p align="center">
  <img src="docs/screenshots/01-store-top-up.png" alt="Store" width="32%"/>
  <img src="docs/screenshots/05-send-approve-qr.png" alt="Approve a send on your phone" width="32%"/>
  <img src="docs/screenshots/07-collect.png" alt="Collect" width="32%"/>
</p>

The official Unreal Engine plugin for [INVO Network](https://ourinvo.com). Sell currency packs through INVO's hosted checkout, sell in-game items, and let players send currency to friends or move it to another INVO game, with every send approved on the player's phone.

- **`UInvoSubsystem`**: the whole API as a Game Instance Subsystem, in C++ and Blueprint. Every call answers once with an `FInvoResult` (`bOk`, `Data`, `Error`) carrying INVO's stable error codes.
- **A ready-made wallet** (`UInvoWalletSubsystem`): Store, Send, Transfer, Collect and phone screens in Slate, the same screens and copy as INVO's Unity and Godot wallets. Open it with one node.
- **Phone approval**: a QR code on desktop (`UInvoQrCodeLibrary`, encoded in-process), the system browser on phones (`UInvoHostedApprovalSubsystem`).
- **Error checks** in `UInvoLibrary`: Is Insufficient Balance, Is Rate Limited, Is Receiver Not Enrolled and more, so your UI never parses strings.
- **Same rules as INVO's Unity and Godot SDKs**: https only, money calls never retried automatically, an item purchase saved before it is sent, idempotency keys on every purchase and send, and no production key in a build.
- **Automation tests** under `InvoSDK.*`.

### How calls are routed

```
                        player token (safe to ship)
  Your game ──────────────────────────────────────────▶ INVO  /api/sdk/*   balance, destinations,
     │                                                                     pending collect, phone approval
     │  commerce calls (store, checkout, purchase, send, transfer, claim, phone change)
     │
     ├── Sandbox, Development builds:  ivsdk_test_ key from your local settings ─▶ INVO sandbox
     │
     └── Production:  player token ─▶ YOUR game server ─▶ adds the ivsdk_live_ key ─▶ INVO
```

Your Platform API key never ships in a build. Shipping builds refuse direct sandbox mode.

---

## Installation

### Prerequisites

- Unreal Engine 5.8
- Visual Studio 2022 with the "Game development with C++" workload (Windows)
- An INVO developer account: free sandbox keys in Test mode at [console.invo.network/test](https://console.invo.network/test)

### Install

Install from Fab, or copy this repository into your project's `Plugins/InvoSDK` folder:

```
YourProject/
└── Plugins/
    └── InvoSDK/
        ├── Content/
        ├── Resources/
        ├── Source/
        └── InvoSDK.uplugin
```

Enable **Edit > Plugins > INVO Network SDK** and restart the editor.

### Configure

**Project Settings > Plugins > Invo SDK** (saved to `DefaultEngine.ini`, safe to commit):

| Setting | What it is |
|---|---|
| Environment | Sandbox or Production |
| Sandbox Game ID / Production Game ID | Numeric game IDs from the console |
| Game ID | The ID behind the `invo-sdk-<GameId>` return link for phone approval |
| Game Server URL | Production: your server that forwards commerce calls with your `ivsdk_live_` key |
| Player Token Endpoint | Production: your endpoint that mints player tokens (`{"token", "identity_id"}`) |
| Checkout Session Endpoint | Production: your endpoint that creates hosted checkout sessions |
| Game Name, Currency Name | Display only |

**Project Settings > Plugins > Invo SDK (Local)** holds the **Sandbox Platform API key** (`ivsdk_test_…`). It is saved per user (`EditorPerProjectUserSettings`), never to a file you commit, and is not read in Shipping builds. On CI, set `INVO_SANDBOX_SECRET` instead.

---

## Quick Start

### Try the wallet in 30 seconds

Open `/InvoSDK/Map/InvoWalletDemo` and press Play. With nothing configured, the **INVO Wallet Demo** actor switches the SDK to its offline mock (Development builds only) and signs in a demo player, so every screen works with no network: buy a pack, send to a phone, approve with the QR code, collect. Press F8 to toggle the wallet. Add your sandbox key in Project Settings and the same map talks to the real sandbox.

In your own game: **Get Game Instance > Invo Wallet Subsystem > Open Wallet** (`Store`, `Send`, `Transfer`, `Collect` or `Phone`). Set the items it sells with **Set Item Catalog**, and listen to **On Wallet Changed** to refresh your HUD.

### Blueprint

1. **Get Game Instance > Invo Subsystem**.
2. Sandbox: **Login Sandbox** (email, phone, display name). Production: **Login Via Backend** with whatever JSON your token endpoint expects.
3. **Get Balance**, **Get Game Items**, **Open Checkout** ("4.99"), **Buy Item** (see [Buying an item](#buying-an-item)): each has an **On Done** event with an `Invo Result`. Break it: `Ok`, `Data` (JSON), `Error`.
4. Bind **On Request Failed** once for global error UI.

### C++

```cpp
#include "InvoSubsystem.h"
#include "InvoLibrary.h"

void AMyHUD::BeginPlay()
{
    Super::BeginPlay();
    UInvoSubsystem* Invo = GetGameInstance()->GetSubsystem<UInvoSubsystem>();

    Invo->GetBalanceNative([](const FInvoResult& Result)
    {
        if (!Result.bOk)
        {
            UE_LOG(LogTemp, Warning, TEXT("Balance failed: HTTP %d %s"), Result.Error.Status, *Result.Error.Code);
            return;
        }
        // Result.Object() is the parsed JSON: {"balances": [...]}. An empty array is a new player.
    });
}
```

### Buying an item

```cpp
// When the item's screen opens. An open sale keeps its own quantity and price.
int32 Quantity = 1;
FString Price = TEXT("50");                              // today's price
Invo->GetOpenSale(TEXT("sword_01"), Quantity, Price);    // changes both when a sale is still open
Invo->CheckOpenSaleNative(TEXT("sword_01"), [](EInvoSaleResult Sale, const FInvoResult&) { /* asks how it ended, never buys */ });

// Only when the player taps Buy, with the quantity and price on the screen.
Invo->BuyItemNative(TEXT("sword_01"), TEXT("Iron Sword"), Quantity, Price, [](EInvoSaleResult Sale, const FInvoResult& Result)
{
    switch (Sale)
    {
    case EInvoSaleResult::Sold:           /* call SaleWasNotSeen, show "Purchase Complete" with a Done button: see below */ break;
    case EInvoSaleResult::NotEnoughCoins: /* offer a top-up with OpenCheckout */ break;
    case EInvoSaleResult::Checking:       /* "We're checking your purchase. You won't be charged twice." */ break;
    case EInvoSaleResult::Refused:        /* nothing was sold: Result.Error says why */ break;
    case EInvoSaleResult::NotSaved:       /* nothing was sent: this device can't save the sale */ break;
    default:                              /* Over, NeverSold, ShowAgain: open the item's screen again */ break;
    }
});
```

In Blueprint: **Get Open Sale**, **Check Open Sale** and **Buy Item**, with a **Switch on EInvoSaleResult** on the answer.

When the answer to a purchase is lost, the player may have been charged. `BuyItem` saves each sale in `Saved/InvoSDK/OpenSales` before it sends it, and goes on with the **same** sale until it knows how it ended, also after a restart. INVO never charges the same sale twice. The files hold no key, no token and no email address. The player and the sandbox key are only in them as a hash.

- When `BuyItem` or `CheckOpenSale` answers `Sold`, call `SaleWasNotSeen(ItemId)` first. Then, if the item's screen is open, show "Purchase Complete" with one button, Done, and no Buy button. On Done call `SaleWasSeen(ItemId)`. Never close the message by a timer. A player who saw no result could buy the item again.
- Until `SaleWasSeen`, the sale stays on the device, marked as sold, also after a restart. The next `CheckOpenSale` says `Sold` again, or `Over` if it was refunded since. The next `BuyItem` says `Sold` too, once, and sends nothing. If you call neither function, a `Sold` that was delivered counts as seen. The wallet does all this itself. Another device, a deleted file or a changed email does not know the mark, so also show the player what they own.
- Never call `BuyItem` by yourself, not at the start and not when a screen opens. If the first try never arrived, the next one is the first charge.
- Give the item from your server, on INVO's `item.purchased` webhook, once per `order_id`. Not from the answer in the game.
- Sales are filed under the game ID, so set **Sandbox Game ID** and **Production Game ID** before you sell, and don't change them.
- `PurchaseItem` is one plain call for a game that saves its own sales. Save the `ClientRequestId` **before** the call and send the same one until you know the end. `IsDuplicateRequest` does not mean "bought": read `original_status` with `GetErrorBodyString`. It is `completed`, `refunded`, `cancelled` or `failed`; without it you don't know yet.

### Your game server and open sales

In production your game server passes the purchase on to INVO. For open sales it needs a few more things:

- Pass INVO's HTTP status and body on unchanged, also for errors.
- `GET /api/item-purchases/order-details?client_request_id=ID` answers 200 with `{"state":"sold"}`, `"over"`, `"unsure"` or `"not_sold"`. Say `not_sold` only when INVO's own order details answer 404 with the message "Order not found", for the same app and environment, at least 15 minutes after the last try by your server's clock.
- `GET /api/open-sales` answers 200 with `{"sales":[{"client_request_id","item_id","item_quantity","unit_price"}]}` for the signed-in player. The plugin asks for it when a saved sale can't be read.
- When a purchase comes with another ID while the player has an unsure sale of that item, first ask INVO how that sale ended. If it is still unsure, or turns out to be sold, answer 400 with `error_code` `SALE_OPEN` and that sale in `"sale"`. Do this for every item, and find the player by your own player ID, not by the email. The plugin then drops its own ID and goes on with that sale. So only send `SALE_OPEN` for an ID that INVO never sold:
  - Save every ID in your database before you send it to INVO, and keep it. All your servers need one database.
  - If you have no record of an ID, ask INVO's order details about it first. Refuse it only when INVO answers "Order not found". When you get no clear answer, answer 502.
  - Save which ID you refused, and for which sale, before you answer. Give that ID the same `SALE_OPEN` every time, also for `order-details`, and never send it to INVO.
- Never answer 409 yourself: a 409 is INVO's.

A saved sale protects one device, and the plugin knows the player only by email. After a changed email, on a second device or with a lost file, `SALE_OPEN` protects the player while your server doesn't know how the first sale ended. It does not when your server already knows that the first one is sold: the next tap on Buy is then a new sale. So show the player what they already own. In direct sandbox mode there is no such cover.

Without the other two answers, a lost sale stays open until the player taps Buy again, and an item whose saved sale can't be read can't be bought on that device.

### When a send or transfer fails

The plugin sends each of these calls once. No answer does not mean that nothing happened: the send or transfer can have started, with its amount set aside.

- You have a `transaction_id`: read `GetSendStatus` / `GetTransferStatus` before telling the player it failed.
- You have none, because the answer to `InitiateSend` / `InitiateTransfer` was lost: call it again with the **same** `ClientRequestId`, when the player asks for it. That never starts it twice. If the first call got through, you get a 409 (`IsDuplicateRequest`) without a `transaction_id`, so the game can't go on to the approval. Say that it was already submitted and read the balance. INVO gives the amount back when nobody approves it in time. Don't start another one by yourself.

Reads (balance, items, status) are retried on 5xx, network errors and short 429s.

---

## Phone approval

Sends and transfers are approved on the player's phone. The flow is RFC 8628 (device grant):

1. `InitiateSend` / `InitiateTransfer` returns a `transaction_id`.
2. `BeginPhoneApproval(TransactionId, "send" | "transfer", DefaultApprovalChannel())` returns `device_code`, `verification_uri_complete` and `interval`.
3. Desktop (`"qr"`): show `UInvoQrCodeLibrary::MakeQrCodeTexture(verification_uri_complete)` in an Image widget. Phones (`"app_browser"`): open it with `UInvoHostedApprovalSubsystem`, below.
4. Poll `PollPhoneApproval(DeviceCode)` every `NextPollInterval(...)` seconds until `status` is `approved` (or `access_denied` / `expired_token`).
5. `SettlePhoneApproval(TransactionId, Flow, DeviceCode)` moves the money. It is single use and never retried; on an error read the status first.

For a first-time phone the poll carries an `enrollment` block with a match code; answer it with `ConfirmPhoneEnrollment(DeviceCode, bApprove)` (see the match-code prompt below).

A player with no passkey yet needs no separate step. Initiate succeeds and `UInvoLibrary::IsPasskeyEnrolmentRequired(Result)` is true: run the same approval, and the page sets up the passkey and approves in the same visit. Two refusals to know:

- `409 PASSKEY_REQUIRED` at initiate (`IsPasskeyRequired`): only for a game that is not on the INVO SDK, or one that asks for an emailed code before a player's first passkey. Nothing was held; the player sets up a passkey, then you initiate again.
- `403 PASSKEY_SCOPE_GAME` at settle (`IsPasskeyScopeGame`): a first passkey that only another game confirmed approves that game's transactions only. Nothing moved. Show `Message`, then begin the approval again for the same transaction; the page sets up a passkey for your game.

```cpp
UTexture2D* Qr = UInvoQrCodeLibrary::MakeQrCodeTexture(VerificationUriComplete); // 8 px per module, 4-module quiet zone
QrImage->SetBrushFromTexture(Qr);
```

The QR encoder (`Private/InvoQrCodeCore.h`, ISO/IEC 18004 byte mode) runs in the game, so the approval link never goes to a third-party QR service. It is checked bit for bit against Project Nayuki's reference encoder.

### Hosted approval on mobile (system browser)

Transfers, sends and claims can be approved with a passkey on **Invo's hosted approval page** instead of an SMS PIN. On iOS and Android the plugin opens that page in the **system browser** and tells you when the player is back. Nothing in the plugin can move money: settlement happens on your server, with a value the client never sees.

#### Two halves

```
┌──────────────────────────────────────────────────────────────────────────────┐
│                       HOSTED APPROVAL (MOBILE)                               │
├──────────────────────────────────────────────────────────────────────────────┤
│  Game client          Your Server                 Invo API        Browser    │
│    │                      │                          │               │       │
│    │──"approve tx 123"───▶│                          │               │       │
│    │                      │─POST /api/sdk/approvals/device/begin──▶  │       │
│    │                      │  {transaction_id, flow, channel:"app_browser"}   │
│    │                      │◀─{device_code, verification_uri_complete,        │
│    │                      │    user_code, expires_in, interval}      │       │
│    │◀─handoff (NO device_code)                       │               │       │
│    │                      │                          │               │       │
│    │──OpenHostedApproval(VerificationUriComplete)────────────────────▶│      │
│    │                      │                          │◀──passkey─────│       │
│    │                      │──poll (device_code)─────▶│               │       │
│    │◀─poll relay {enrollment?}                       │               │       │
│    │  match-code prompt → decision                   │               │       │
│    │──decision───────────▶│─POST .../confirm-enrollment {device_code,decision}│
│    │                      │                          │               │       │
│    │◀════ invo-sdk-<GameId>://done  (carries NOTHING) ══════════════│       │
│    │──"poll now"─────────▶│──poll → approved────────▶│               │       │
│    │                      │─POST /transfers/<id>/approve {device_code}──▶    │
└──────────────────────────────────────────────────────────────────────────────┘
```

**Server half (yours).** Call `POST /api/sdk/approvals/device/begin` with `{transaction_id, flow, "channel": "app_browser"}`. The response is RFC 8628-shaped: keep `device_code` on the server — it is what polls and what settles — and hand the client only `verification_uri_complete`, `user_code`, `expires_in` and `interval` (`FInvoHostedApprovalHandoff`; `ParseHostedApprovalHandoff` reads it and ignores a `device_code` relayed by mistake). **Start polling on `interval` the moment `begin` returns**, not when the client says the page is done: the page can finish while the game is backgrounded, and the return signal is only a hint to poll sooner. When the poll says approved, call the approve endpoint with `device_code`.

**Client half (this plugin).** `UInvoHostedApprovalSubsystem` (a `GameInstanceSubsystem`, Blueprint and C++) does two things and nothing else:

```cpp
#include "InvoHostedApproval.h"

UInvoHostedApprovalSubsystem* Hosted = GetGameInstance()->GetSubsystem<UInvoHostedApprovalSubsystem>();

// 1. Open the page in the system browser (FPlatformProcess::LaunchURL). Never an embedded
//    WebView: WebAuthn does not run in one, so the passkey ceremony would fail before it
//    started. Requires https and a numeric GameId in Project Settings > Plugins > Invo SDK.
Hosted->OnApprovalPageFinished.AddDynamic(this, &AMyPlayerController::PollSoonerPlease); // wake-up only
if (!Hosted->OpenHostedApproval(Handoff.VerificationUriComplete))
{
    ShowFallbackCode(Handoff.UserCode);
}

// 2. Your server was already polling since `begin`; OnApprovalPageFinished just asks it to
//    poll now. Remove the binding in EndPlay:
//    Hosted->OnApprovalPageFinished.RemoveDynamic(this, &AMyPlayerController::PollSoonerPlease);
```

Blueprint: `Get InvoHostedApprovalSubsystem` → `Open Hosted Approval` and bind `On Approval Page Finished`.

- `OnApprovalPageFinished` fires when the game returns to the foreground after `OpenHostedApproval` — on both platforms the `invo-sdk-<GameId>://done` navigation is what brings the game back. It means **"poll now"** — never "approved". Approved, denied and expired all return on the same bare URL; the truth is your server's poll. Nothing beyond the scheme is ever read, so a value smuggled onto the URL cannot tell the game anything.
- Games with their own deep-link plumbing can call `HandleDeepLink(Url)` (matches only the scheme) or `NotifyApprovalPageFinished()`.

#### First-time phones: no prompt on mobile

For `channel: "app_browser"` the phone running the page **is** the device that opened it, so Invo **auto-confirms** the enrolment: the poll goes straight from pending to approved and the game shows nothing. There is no "come back, answer on the game screen, reopen" dance on iOS/Android.

The match-code prompt API below exists for games that run the same flow on a screen that is *not* the phone (tablet/desktop builds of a mobile title, where the poll carries `enrollment: {state, device_label, match_code, requested_at}`). It is not required on mobile.

| `state` | The plugin shows | Player action |
|---|---|---|
| `awaiting_screen` | "Set up INVO on "`<device_label>`"? Code `<match_code>`. Say Yes only if the phone you just opened shows this code." with **Yes** / **No** | Decision goes to your server as `approve` / `deny` |
| `confirmed` | "Finishing on "`<device_label>`"…" with one button, **Stop it (wrong code)** | Stop sends `deny` — the server lets a deny override a pending confirm |
| `denied` / absent | nothing | — |

```cpp
// Each poll tick, relay the poll's `enrollment` block. ParseEnrollmentState returns an empty
// State when the block is absent; the subsystem shows, hides, or ignores an unchanged block.
FInvoEnrollmentState Enrollment;
UInvoHostedApprovalLibrary::ParseEnrollmentState(PollJson, Enrollment);
Hosted->ApplyEnrollmentStateNative(Enrollment, [this](EInvoEnrollmentDecision Decision)
{
    MyServer->ConfirmEnrollment(UInvoHostedApprovalLibrary::DecisionToWire(Decision)); // "approve" | "deny"
});
```

Blueprint: `Apply Enrollment State` with a `Decision` event each poll tick. `ShowEnrollmentPrompt` and `ShowEnrollmentFinishing` are also callable directly. The default surface is a Slate overlay on the game viewport (`SInvoEnrollmentPrompt`) that needs no UMG asset. To draw the prompt in your own UMG, set `bUseBuiltInPrompt = false`, bind `OnEnrollmentPromptRequested(Message, bFinishing)` / `OnEnrollmentPromptHidden`, and call `SubmitEnrollmentDecision` from your buttons — the copy is passed in, so your widget only lays it out. Labels and codes come from the server and are sanitised for display (tags, control and Unicode format characters removed; the label is capped at 32 characters and quoted, codes at 64). In the finishing state `SubmitEnrollmentDecision` always delivers `Deny`, whatever a custom widget passes.

#### Registering the return scheme

The return scheme is `invo-sdk-<GameId>`, derived from the numeric **GameId** in **Project Settings > Plugins > Invo SDK** (`DefaultEngine.ini`, `[/Script/InvoSDK.InvoSDKSettings]`, `GameId=12345`) and nothing else; the server derives the same value. The editor refuses a non-numeric value.

**Android** is automatic: `InvoSDK_Android_UPL.xml` adds the intent-filter to the **stock** game activity (`com.epicgames.unreal.GameActivity`, or `com.epicgames.ue4.GameActivity` on UE4) at package time, reading the same setting. If your project replaces the launch activity with its own, the UPL does nothing and you add the snippet by hand:

```xml
<intent-filter>
  <action android:name="android.intent.action.VIEW" />
  <category android:name="android.intent.category.DEFAULT" />
  <category android:name="android.intent.category.BROWSABLE" />
  <data android:scheme="invo-sdk-12345" />
</intent-filter>
```

**iOS** needs one manual step — one line in `DefaultEngine.ini` (or paste the XML into **Project Settings > Platforms > iOS > Extra PList Data**), replacing `12345` with your game id:

```ini
[/Script/IOSRuntimeSettings.IOSRuntimeSettings]
AdditionalPlistData=<key>CFBundleURLTypes</key><array><dict><key>CFBundleURLName</key><string>invo-sdk-12345</string><key>CFBundleURLSchemes</key><array><string>invo-sdk-12345</string></array></dict></array>
```

Without it, Safari cannot open `invo-sdk-12345://done` and the player returns to the game by hand; the flow still completes because the poll is the truth. A custom scheme can be claimed by another app on Android; that is why the callback carries nothing.

#### Native bridges (optional)

The plugin opens the page with `FPlatformProcess::LaunchURL`: Safari on iOS, the default browser on Android. Both run WebAuthn. An `ASWebAuthenticationSession` (iOS) or Custom Tabs (Android) bridge gives a sheet that closes itself on return; the plugin does not ship one. If you add one, keep the contract: open only `https`, read nothing from the callback URL, and call `NotifyApprovalPageFinished()` when the sheet closes.


---

## API Reference

### `UInvoSubsystem`

| Area | Calls |
|---|---|
| Config | `Setup(Environment, BaseUrlOverride)`, `DefaultBaseUrl`, `IsCommerceReady`, `CommerceProblem`, `GetEnvironment`, `GetGameId` |
| Player | `SetPlayerToken`, `LoginViaBackend`, `LoginSandbox`, `SetActivePlayer`, `GetBalance`, `GetDestinations("send" or "transfer")`, `GetPendingCollect` |
| Phone approval | `BeginPhoneApproval`, `PollPhoneApproval`, `ConfirmPhoneEnrollment`, `SettlePhoneApproval`, `IsPastStep`, `NextPollInterval`, `DefaultApprovalChannel` |
| Store | `GetGameItems`, `OpenCheckout(UsdAmount)`, `BuyItem`, `GetOpenSale`, `CheckOpenSale`, `SaleWasNotSeen`, `SaleWasSeen`, `PurchaseItem` |
| Send, transfer, collect | `InitiateSend`, `InitiateTransfer`, `ClaimCurrency`, `ClaimTransfer`, `GetSendStatus`, `GetTransferStatus` |
| Phone number | `ChangePlayerPhone`, `CreatePhoneChangeRequest`, `GetPhoneChangeRequest` |
| Events | `OnLoggedIn`, `OnBalanceUpdated`, `OnCheckoutOpened`, `OnRequestFailed` |

A player token that expires mid-session (`SDK_TOKEN_EXPIRED`) is re-minted once through the Player Token Endpoint and the call is resent; concurrent calls share one refresh.

### `FInvoResult` and `FInvoError`

`FInvoResult { bOk, Data, Error }`. `FInvoError { Message, Code, Status, RequestId, Body }`: `Code` is INVO's stable code (`DUPLICATE_REQUEST`, `RECEIVER_NOT_ENROLLED`, `KEY_FOR_OTHER_ENVIRONMENT`, …). Quote `RequestId` when contacting support.

### `UInvoLibrary`

- Validation: `IsE164Phone`, `FormatMoney`, `NewClientRequestId`, `IsValidMoney` (C++)
- Security: `SecureBaseUrlProblem`, `KeyEnvironment`
- Error checks: `IsTokenExpired`, `IsKeyForOtherEnvironment`, `IsReceiverNotEnrolled`, `IsInsufficientBalance`, `IsPhoneShareApprovalRequired`, `IsPhoneChangeRequiresVerification`, `IsPasskeyRecoveryCooldown`, `IsPasskeyRequired`, `IsPasskeyScopeGame`, `IsDuplicateRequest`, `IsRateLimited`, `GetRetryAfterSeconds`, `GetErrorBodyString`

### `UInvoWalletSubsystem`

`OpenWallet(Panel)`, `CloseWallet`, `ToggleWallet`, `IsWalletOpen`, `SetItemCatalog`, `OnWalletVisibilityChanged`, `OnWalletChanged`. The wallet is drawn in Slate over the game viewport and uses Project Settings > Invo SDK > Game Name and Currency Name. `AInvoWalletDemoActor` opens it on BeginPlay and toggles it with F8.

`UInvoSubsystem::EnableOfflineMock()` (Development builds) answers every call locally with demo data: the wallet, your own UI and the automation tests can run with no network or credentials.

### `UInvoQrCodeLibrary`

`MakeQrCodeTexture(Text, PixelsPerModule, QuietZoneModules, DarkColor, LightColor)` and, in C++, `EncodeQrModules(Text, OutSize, OutModules)`.

### Low-level requests (1.x)

`UInvoSDKApiManager::InvoRequest` (an async Blueprint node with `OnSuccess` / `OnFail`) and `UInvoSDKJsonHelpers` are kept for 1.x projects. New code should use `UInvoSubsystem`, which adds the routing, validation, retries and error codes above.

---

## Tests

Session Frontend > Automation, filter `InvoSDK`, or:

```
UnrealEditor-Cmd.exe <Project>.uproject -ExecCmds="Automation RunTests InvoSDK;Quit" -unattended -nopause -NullRHI
```

| Suite | Covers |
|---|---|
| `InvoSDK.Core.*` | money and phone validation, URL and key rules, error parsing, HTTP retry rules (fake transport, no network), approval helpers, QR encoding |
| `InvoSDK.HostedApproval.*` | the hosted approval helpers, parsers and return-link handling |

---

## Support

- Documentation: [docs.invo.network](https://docs.invo.network)
- Developer console: [console.invo.network](https://console.invo.network) (sandbox keys in Test mode at [console.invo.network/test](https://console.invo.network/test))
- Email: support@ourinvo.com
- Website: [ourinvo.com](https://ourinvo.com)

---

## Changelog

### 2.1.2

- **Please update if you sell items.** When the answer to a purchase got lost, a player could be charged twice: the wallet made a new `client_request_id` each time its confirm screen opened. The wallet now saves the sale before it sends it and goes on with the same one, also after a restart.
- **The wallet no longer shows "Purchase Complete" for a purchase that is still running.** `IsDuplicateRequest` was true for `IDEMPOTENCY_IN_PROGRESS`. It is now true only for `DUPLICATE_REQUEST`, and for a duplicate send or transfer, where INVO sends no code.
- **"Purchase Complete" in the wallet now stays until the player presses Done.** It closed by itself before. If the wallet is closed first, the next opening of the item shows it again, so nobody buys twice because they saw no result.
- New: `BuyItem`, `GetOpenSale`, `CheckOpenSale`, `SaleWasNotSeen` and `SaleWasSeen`, in C++ and Blueprint. They do the same for your own shop.
- `PurchaseItem`, `InitiateSend` and `InitiateTransfer` now send once. Before, they sent the same call again after a network error or 5xx. A refusal of the second try could hide that a purchase was charged, and a send or transfer that had started lost its `transaction_id`.
- **What to do:** if your game makes a new `ClientRequestId` for each try, move to `BuyItem`. In production, see "Your game server and open sales".

### 2.1.1

- **Please update if you use the `Invo Request` node (`UInvoSDKApiManager`).** In Editor, Development and Debug builds it wrote INVO's full answers to the log. An answer can hold a player's email address, phone number or session token. The plugin now writes only the HTTP status. Your game still gets the full answer, so your code doesn't change. Calls through `UInvoSubsystem` never wrote answers to the log.
- **The address of a checkout or approval page stays out of the log when the page opens.** Unreal itself writes every address it opens to the log on Windows and iOS, and these addresses can hold a session or an approval code. The plugin now silences that part of Unreal's log while it opens the page. One case is left: on iOS, Unreal still writes the address when the page can't be opened.
- The plugin no longer writes a refused game ID or server address to the log, in case somebody pastes a key into that field.
- Unreal can write the address of a request to the log when the request fails or times out. The addresses `UInvoSubsystem` builds hold no email address, phone number or key. Don't put any of these into the addresses you choose yourself: your own server's addresses in the settings, and the `Invo Request` node.
- Shipping builds write no log unless you switched logging on for them.
- **What to do:** if you shared logs from Editor, Development or Debug builds with an older version, delete them. If a log holds a key, replace that key in the INVO console. Sessions and approval codes run out by themselves.

### 2.1.0

- `UInvoLibrary::IsPasskeyEnrolmentRequired(Result)` reads `passkey_enrolment_required` from an initiate result (false when absent): the sender has no passkey yet and the approval page sets one up.
- `UInvoLibrary::IsPasskeyRequired` (409 `PASSKEY_REQUIRED`) and `IsPasskeyScopeGame` (403 `PASSKEY_SCOPE_GAME`). Both keep the server's sentence in `FInvoError::Message`, and the wallet shows it.

### 2.0.0

- **`UInvoSubsystem`**: the full INVO API in C++ and Blueprint (player, store, checkout, item purchase, send, transfer, collect, claim, phone change, phone approval), at parity with INVO's Unity and Godot SDKs.
- **Commerce routing**: sandbox key straight to INVO in Development builds only; production through your game server with the player token. Shipping builds refuse direct mode.
- **`FInvoResult` / `FInvoError`** with INVO's stable error codes and the `UInvoLibrary` error checks.
- **HTTP rules**: https only (loopback exempt), retries only for reads, redacted URLs in logs, sanitised headers, single-flight token refresh.
- **Wallet**: `UInvoWalletSubsystem`, a Slate wallet with Store, Send, Transfer, Collect and phone screens, and `AInvoWalletDemoActor` with the `InvoWalletDemo` map. Replaces the 1.x UMG widgets and demo map.
- **Offline mock**: `EnableOfflineMock()` for demos and UI work without credentials (Development builds only).
- **QR codes**: `UInvoQrCodeLibrary` for desktop phone approval.
- **Hosted approval on mobile**: `UInvoHostedApprovalSubsystem` opens INVO's hosted approval page in the system browser and returns on `invo-sdk-<GameId>://done`.
- **Settings**: sandbox and production game IDs, game server and endpoint URLs; the sandbox key moved to per-user local settings.
- Automation tests under `InvoSDK.Core` and `InvoSDK.HostedApproval`.

### 1.0.0

- Initial release: `UInvoSDKApiManager`, JSON helpers, UMG widgets, sandbox and production.
