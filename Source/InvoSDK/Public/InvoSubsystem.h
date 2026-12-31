#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "InvoTypes.h"
#include "InvoSubsystem.generated.h"

class FInvoHttp;
class FJsonObject;
struct FInvoRawResponse;
struct FInvoOpenSale;
enum class EInvoAnswer : uint8;

/** What BuyItem and CheckOpenSale answer. */
UENUM(BlueprintType)
enum class EInvoSaleResult : uint8
{
    /** The player bought it, now or in an earlier try. Show it as bought, without a Buy button until the item is opened again. */
    Sold,
    /** Nothing was sold. Offer a top up, or a smaller quantity. */
    NotEnoughCoins,
    /** Not clear yet. Show "We're checking your purchase. You won't be charged twice." The next BuyItem goes on with this sale. */
    Checking,
    /** An earlier try was refunded, cancelled or failed. The next BuyItem is a new sale. */
    Over,
    /** An earlier try never went through and cost nothing. The next BuyItem is a new sale. */
    NeverSold,
    /** Nothing was sent, or another open sale of this item was found. Show the item again, with GetOpenSale's quantity and price, and call CheckOpenSale: that sale can be sold already. */
    ShowAgain,
    /** Nothing was sent: this device cannot save or read the sale, such as a full disk. */
    NotSaved,
    /** Nothing was sold. Error says why. */
    Refused,
    /** CheckOpenSale only: no sale of this item has an unknown end. */
    NoOpenSale
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FInvoLoggedIn, const FString&, IdentityId);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FInvoBalanceUpdated, const FInvoResult&, Balance);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FInvoCheckoutOpened, const FString&, Url);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FInvoRequestFailed, const FInvoError&, Error);
DECLARE_DYNAMIC_DELEGATE_TwoParams(FInvoSaleDelegate, EInvoSaleResult, Sale, const FInvoResult&, Result);
using FInvoSaleCallback = TFunction<void(EInvoSaleResult, const FInvoResult&)>;

/**
 * The INVO Network API for Unreal: Get it with GetGameInstance()->GetSubsystem<UInvoSubsystem>()
 * or the "Invo Subsystem" Blueprint node. Configured from Project Settings > Plugins > Invo SDK.
 *
 * Two kinds of call, routed the same way as INVO's Unity and Godot SDKs:
 *  - Player calls (balance, destinations, pending collect, phone approval) use a short-lived
 *    player token. Your backend mints it; call LoginViaBackend or SetPlayerToken. Safe to ship.
 *  - Commerce calls (store items, checkout, item purchase, send, transfer, claim, phone change)
 *    need the Platform API key. In the sandbox (Development builds only) the SDK sends them
 *    straight to INVO with your ivsdk_test_ key from Project Settings > Invo SDK (Local) or
 *    INVO_SANDBOX_SECRET. In production they go to YOUR game server (Game Server URL) with the
 *    player's token, and your server attaches the ivsdk_live_ key. A production key never ships
 *    in a build, and Shipping builds refuse direct mode.
 *
 * Every call answers once on its delegate with an FInvoResult. Money calls are never retried
 * automatically; a failure there is ambiguous about the money, so read the status before telling
 * the player it failed.
 */
UCLASS()
class INVOSDK_API UInvoSubsystem : public UGameInstanceSubsystem
{
    GENERATED_BODY()

public:
    virtual void Initialize(FSubsystemCollectionBase& Collection) override;
    virtual void Deinitialize() override;

    // ---------------- events ----------------

    /** A player token is set and player calls are ready. */
    UPROPERTY(BlueprintAssignable, Category = "InvoSDK")
    FInvoLoggedIn OnLoggedIn;

    /** Re-broadcast after GetBalance succeeds. */
    UPROPERTY(BlueprintAssignable, Category = "InvoSDK")
    FInvoBalanceUpdated OnBalanceUpdated;

    /** A hosted checkout page was opened in the system browser. */
    UPROPERTY(BlueprintAssignable, Category = "InvoSDK")
    FInvoCheckoutOpened OnCheckoutOpened;

    /** Any call failed. Hook global error UI or logging here. */
    UPROPERTY(BlueprintAssignable, Category = "InvoSDK")
    FInvoRequestFailed OnRequestFailed;

    // ---------------- configuration ----------------

    /** Re-configure at runtime (the settings are applied on start). An invalid BaseUrlOverride
     *  leaves the previous configuration intact and returns false. The player token survives. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Config")
    bool Setup(EInvoEnvironment InEnvironment, const FString& BaseUrlOverride = TEXT(""));

    UFUNCTION(BlueprintPure, Category = "InvoSDK|Config")
    EInvoEnvironment GetEnvironment() const { return Environment; }

    UFUNCTION(BlueprintPure, Category = "InvoSDK|Config")
    FString GetGameId() const { return GameId; }

    /** "https://sandbox.invo.network/sandbox" or "https://invo.network". */
    UFUNCTION(BlueprintPure, Category = "InvoSDK|Config")
    static FString DefaultBaseUrl(EInvoEnvironment InEnvironment);

    /** True when commerce calls can go out now: a sandbox key in a Development build, or a Game Server URL in production. */
    UFUNCTION(BlueprintPure, Category = "InvoSDK|Config")
    bool IsCommerceReady() const;

    /** Why commerce calls cannot go out, or empty when they can. */
    UFUNCTION(BlueprintPure, Category = "InvoSDK|Config")
    FString CommerceProblem() const;

    /** True when a sandbox key, a Player Token Endpoint or a Game Server URL is configured. */
    UFUNCTION(BlueprintPure, Category = "InvoSDK|Config")
    bool HasCredentials() const;

    /** Development builds only: answer every call from the built-in offline mock (canned sandbox
     *  responses, no network, no credentials) so UI work and demos run anywhere. Refused in Shipping. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Config")
    void EnableOfflineMock();

    UFUNCTION(BlueprintPure, Category = "InvoSDK|Config")
    bool IsOfflineMock() const { return bOfflineMock; }

    // ---------------- player ----------------

    /** Hand the SDK a player token your backend minted. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Player")
    void SetPlayerToken(const FString& Token, const FString& IdentityId = TEXT(""));

    UFUNCTION(BlueprintPure, Category = "InvoSDK|Player")
    bool HasPlayerToken() const { return !PlayerToken.IsEmpty(); }

    /** Who the wallet acts for. Your game knows the signed-in player; set them once after login. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Player")
    void SetActivePlayer(const FString& Email, const FString& Phone, const FString& DisplayName);

    UFUNCTION(BlueprintPure, Category = "InvoSDK|Player")
    void GetActivePlayer(FString& Email, FString& Phone, FString& DisplayName) const { Email = PlayerEmail; Phone = PlayerPhone; DisplayName = PlayerName; }

    /** POSTs PayloadJson (whatever your backend needs) to the Player Token Endpoint, which answers
     *  {"token", "identity_id"?}. On success the SDK is logged in and re-mints through the same
     *  endpoint once when a token expires. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Player", meta = (AutoCreateRefTerm = "OnDone"))
    void LoginViaBackend(const FString& PayloadJson, const FInvoResultDelegate& OnDone);

    /** Sandbox only: mint a player token for an existing sandbox player and log in as them. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Player", meta = (AutoCreateRefTerm = "OnDone"))
    void LoginSandbox(const FString& Email, const FString& Phone, const FString& DisplayName, const FInvoResultDelegate& OnDone);

    /** The player's balances for this game. An empty `balances` array is a new player (0.00), not an error. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Player", meta = (AutoCreateRefTerm = "OnDone"))
    void GetBalance(const FInvoResultDelegate& OnDone);

    /** Games this player can send or transfer to. Direction is "send" or "transfer". */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Player", meta = (AutoCreateRefTerm = "OnDone"))
    void GetDestinations(const FString& Direction, const FInvoResultDelegate& OnDone);

    /** Currency waiting for the player (`pending` rows; `kind` is identity_gate or receiving_confirm). */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Player", meta = (AutoCreateRefTerm = "OnDone"))
    void GetPendingCollect(const FInvoResultDelegate& OnDone);

    // ---------------- phone approval (device grant) ----------------

    /** Starts phone approval for a send or transfer. Flow: transfer | send | send_receipt | transfer_receipt.
     *  Channel: "qr" (show VerificationUriComplete as a QR code) or "app_browser" (phones). Never retried. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Approval", meta = (AutoCreateRefTerm = "OnDone"))
    void BeginPhoneApproval(const FString& TransactionId, const FString& Flow, const FString& Channel, const FInvoResultDelegate& OnDone);

    /** One poll. Data.status is approved | authorization_pending | slow_down | access_denied | expired_token. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Approval", meta = (AutoCreateRefTerm = "OnDone"))
    void PollPhoneApproval(const FString& DeviceCode, const FInvoResultDelegate& OnDone);

    /** Answers "Set up INVO on this phone? Code ####" for a first-time phone. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Approval", meta = (AutoCreateRefTerm = "OnDone"))
    void ConfirmPhoneEnrollment(const FString& DeviceCode, bool bApprove, const FInvoResultDelegate& OnDone);

    /** THE MONEY STEP, after a poll answered approved. Single use, never retried. On an error read
     *  the transaction status before telling the player anything. TRANSACTION_NOT_PENDING comes back
     *  as success with status "not_pending" and already_settled. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Approval", meta = (AutoCreateRefTerm = "OnDone"))
    void SettlePhoneApproval(const FString& TransactionId, const FString& Flow, const FString& DeviceCode, const FInvoResultDelegate& OnDone);

    /** The settle endpoint for a flow (no secrets in it). */
    static FString SettlePath(const FString& TransactionId, const FString& Flow);

    /** Whether current_status proves this flow's step already happened. Fails closed. */
    UFUNCTION(BlueprintPure, Category = "InvoSDK|Approval")
    static bool IsPastStep(const FString& Flow, const FString& CurrentStatus);

    /** RFC 8628 wait before the next poll. Status is the last poll's ("" right after begin). */
    UFUNCTION(BlueprintPure, Category = "InvoSDK|Approval")
    static int32 NextPollInterval(int32 Current, const FString& Status, int32 Stated);

    /** "app_browser" on phones, "qr" everywhere else. */
    UFUNCTION(BlueprintPure, Category = "InvoSDK|Approval")
    static FString DefaultApprovalChannel();

    // ---------------- store ----------------

    /** The game's item catalog from the INVO console. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Store", meta = (AutoCreateRefTerm = "OnDone"))
    void GetGameItems(const FInvoResultDelegate& OnDone);

    /** Creates a hosted checkout for UsdAmount ("4.99") and opens it in the system browser. In
     *  production the session comes from your Checkout Session Endpoint. Only https URLs are opened. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Store", meta = (AutoCreateRefTerm = "OnDone"))
    void OpenCheckout(const FString& UsdAmount, const FInvoResultDelegate& OnDone);

    /**
     * Sells an item for the active player's balance, and never charges twice for one sale. The sale is
     * saved on the device before it is sent. When the answer is lost, the next BuyItem for this item goes
     * on with the SAME sale: same ID, quantity and price, also after a restart. So ask GetOpenSale first and
     * show its quantity and price; other values answer ShowAgain and send nothing. Call it only when the player taps Buy, never by yourself: if the first try never arrived, the next one is the first charge.
     * Give the item from your server, on INVO's item.purchased webhook, once per order_id.
     */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Store", meta = (AutoCreateRefTerm = "OnDone"))
    void BuyItem(const FString& ItemId, const FString& ItemName, int32 Quantity, const FString& UnitPrice, const FInvoSaleDelegate& OnDone);

    /** True when a sale of this item is saved without a known end. Show ITS quantity and price, not today's: BuyItem goes on with it. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Store")
    bool GetOpenSale(const FString& ItemId, int32& Quantity, FString& UnitPrice) const;

    /** Asks how the open sale of this item ended, and sells nothing. For the start of the game and for the
     *  item's screen. In production your game server answers: see "Your game server and open sales" in the README. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Store", meta = (AutoCreateRefTerm = "OnDone"))
    void CheckOpenSale(const FString& ItemId, const FInvoSaleDelegate& OnDone);

    /**
     * For a screen of your own: a player who saw no result may buy again. On Sold, call SaleWasNotSeen first, then
     * show "Purchase Complete" until the player closes it, and call SaleWasSeen there. Until then the sale stays on
     * the device, marked as sold, also after a restart. The next CheckOpenSale says Sold again. The next BuyItem says
     * it too, once, and sends nothing. If you call neither, a Sold that was delivered counts as seen.
     */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Store")
    void SaleWasNotSeen(const FString& ItemId);

    /** Call this when the player presses Done on "Purchase Complete", never by a timer. The item can then be bought again. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Store")
    void SaleWasSeen(const FString& ItemId);

    /** One purchase call, for a game that saves its own sales. Use BuyItem otherwise. Prices are decimal
     *  strings; TotalPrice must equal UnitPrice x Quantity. ClientRequestId comes from NewClientRequestId:
     *  save it before the call, and send the same one again until you know how the sale ended. A new ID
     *  after a lost answer can charge the player twice. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Store", meta = (AutoCreateRefTerm = "OnDone"))
    void PurchaseItem(const FString& ClientRequestId, const FString& ItemId, const FString& ItemName, int32 Quantity,
                      const FString& UnitPrice, const FString& TotalPrice, const FInvoResultDelegate& OnDone);

    // ---------------- send / transfer / collect ----------------

    /** Sends currency to another player's phone (this game or another). Approve it next with BeginPhoneApproval(flow "send"). */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Move", meta = (AutoCreateRefTerm = "OnDone"))
    void InitiateSend(const FString& ClientRequestId, const FString& ReceiverPhone, const FString& ReceivingGameId,
                      const FString& Amount, const FInvoResultDelegate& OnDone);

    /** Moves the active player's own balance to another INVO game. Approve it next with flow "transfer". */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Move", meta = (AutoCreateRefTerm = "OnDone"))
    void InitiateTransfer(const FString& ClientRequestId, const FString& TargetGameId, const FString& Amount,
                          const FInvoResultDelegate& OnDone);

    /** Claims a send with its claim code (for a receiver without phone approval). */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Move", meta = (AutoCreateRefTerm = "OnDone"))
    void ClaimCurrency(const FString& ClaimCode, const FInvoResultDelegate& OnDone);

    /** Claims a transfer with its claim code into TargetCurrencyId. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Move", meta = (AutoCreateRefTerm = "OnDone"))
    void ClaimTransfer(const FString& ClaimCode, const FString& TargetCurrencyId, const FInvoResultDelegate& OnDone);

    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Move", meta = (AutoCreateRefTerm = "OnDone"))
    void GetSendStatus(const FString& TransactionId, const FInvoResultDelegate& OnDone);

    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Move", meta = (AutoCreateRefTerm = "OnDone"))
    void GetTransferStatus(const FString& TransactionId, const FInvoResultDelegate& OnDone);

    // ---------------- phone ----------------

    /** Changes the phone that approves sends. A secured account answers PHONE_CHANGE_REQUIRES_VERIFICATION:
     *  call CreatePhoneChangeRequest instead, which confirms by email. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Phone", meta = (AutoCreateRefTerm = "OnDone"))
    void ChangePlayerPhone(const FString& NewPhone, const FInvoResultDelegate& OnDone);

    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Phone", meta = (AutoCreateRefTerm = "OnDone"))
    void CreatePhoneChangeRequest(const FString& NewPhone, const FInvoResultDelegate& OnDone);

    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Phone", meta = (AutoCreateRefTerm = "OnDone"))
    void GetPhoneChangeRequest(const FString& ChangeRequestId, const FInvoResultDelegate& OnDone);

    // ---------------- native ----------------

    /** C++ entry points take FInvoResultCallback (lambdas); the Blueprint ones forward to these. */
    void GetBalanceNative(FInvoResultCallback Done);
    void GetGameItemsNative(FInvoResultCallback Done);
    void OpenCheckoutNative(const FString& UsdAmount, FInvoResultCallback Done);
    void LoginViaBackendNative(const FString& PayloadJson, FInvoResultCallback Done);
    void LoginSandboxNative(const FString& Email, const FString& Phone, const FString& DisplayName, FInvoResultCallback Done);
    void BeginPhoneApprovalNative(const FString& TransactionId, const FString& Flow, const FString& Channel, FInvoResultCallback Done);
    void PollPhoneApprovalNative(const FString& DeviceCode, FInvoResultCallback Done);
    void ConfirmPhoneEnrollmentNative(const FString& DeviceCode, bool bApprove, FInvoResultCallback Done);
    void SettlePhoneApprovalNative(const FString& TransactionId, const FString& Flow, const FString& DeviceCode, FInvoResultCallback Done);
    void PurchaseItemNative(const FString& ClientRequestId, const FString& ItemId, const FString& ItemName, int32 Quantity, const FString& UnitPrice, const FString& TotalPrice, FInvoResultCallback Done);
    void BuyItemNative(const FString& ItemId, const FString& ItemName, int32 Quantity, const FString& UnitPrice, FInvoSaleCallback Done);
    void CheckOpenSaleNative(const FString& ItemId, FInvoSaleCallback Done);
    /** For a Buy screen: the sale it shows. Buys the saved sale of the item, or this one when none is saved. */
    void BuySaleNative(const FInvoOpenSale& Shown, const FString& ItemName, FInvoSaleCallback Done);
    /** A sale of the active player in the current app and environment, with a new ID. Not saved, not sent. */
    FInvoOpenSale NewSale(const FString& ItemId, int32 Quantity, const FString& UnitPrice) const;
    void InitiateSendNative(const FString& ClientRequestId, const FString& ReceiverPhone, const FString& ReceivingGameId, const FString& Amount, FInvoResultCallback Done);
    void InitiateTransferNative(const FString& ClientRequestId, const FString& TargetGameId, const FString& Amount, FInvoResultCallback Done);
    void ClaimCurrencyNative(const FString& ClaimCode, FInvoResultCallback Done);
    void ClaimTransferNative(const FString& ClaimCode, const FString& TargetCurrencyId, FInvoResultCallback Done);
    void GetSendStatusNative(const FString& TransactionId, FInvoResultCallback Done);
    void GetTransferStatusNative(const FString& TransactionId, FInvoResultCallback Done);
    void ChangePlayerPhoneNative(const FString& NewPhone, FInvoResultCallback Done);
    void CreatePhoneChangeRequestNative(const FString& NewPhone, FInvoResultCallback Done);
    void GetPhoneChangeRequestNative(const FString& ChangeRequestId, FInvoResultCallback Done);
    void GetDestinationsNative(const FString& Direction, FInvoResultCallback Done);
    void GetPendingCollectNative(FInvoResultCallback Done);

    /** Replaces the network for tests and the offline mock (Development builds only). */
    void SetTransportForTesting(TFunction<void(const FString&, const FString&, const TMap<FString, FString>&, const FString&, TFunction<void(const FInvoRawResponse&)>)> Transport);

    /** Direct sandbox key resolution, exposed for tests: INVO_SANDBOX_SECRET, then the local setting. */
    static FString ResolveSandboxSecret();

private:
    EInvoEnvironment Environment = EInvoEnvironment::Sandbox;
    FString GameId;
    FString PlayerToken;
    FString PlayerEmail;
    FString PlayerPhone;
    FString PlayerName;
    bool bOfflineMock = false;
    /** Body re-posted to the token endpoint when a token expires; empty when not logged in via backend. */
    FString TokenEndpoint;
    FString TokenPayloadJson;
    bool bRefreshing = false;
    TArray<TFunction<void(bool)>> RefreshWaiters;

    TSharedPtr<FInvoHttp> Http;
    TSharedPtr<FInvoHttp> GameServerHttp;

    /** IDs of the sales on their way, so one is never sent twice at the same time. */
    TSet<FString> SalesOnTheWay;
    /** Item ID -> the sale that Sold was said about last. It has its own player, who may have changed since. */
    TMap<FString, TSharedPtr<FInvoOpenSale>> LastSold;
    /** IDs of the sales that SaleWasNotSeen was called for. */
    TSet<FString> KeptSold;

    /** The purchase call itself, sent once. */
    void SendPurchase(const FString& ClientRequestId, const FString& ItemId, const FString& ItemName, int32 Quantity, const FString& UnitPrice, const FString& TotalPrice, FInvoResultCallback Done);
    /** Commerce calls go to INVO itself (sandbox, offline mock) and not to the game server. */
    bool GoesStraightToInvo() const;
    void AskAboutSale(const FInvoOpenSale& Sale, FInvoSaleCallback Done);
    void RepairSale(const FInvoOpenSale& Sale, FInvoSaleCallback Done);
    void TellSold(const FInvoOpenSale& Sale, const FInvoResult& Result, const FInvoSaleCallback& Done);
    void FinishSale(const FInvoOpenSale& Sale, EInvoAnswer Answer, const FInvoResult& Result, const FInvoSaleCallback& Done);

    TMap<FString, FString> PlayerAuth() const;

    /** Player-token call with one re-mint + resend on SDK_TOKEN_EXPIRED (a token 401 is refused
     *  before the route runs, so that one resend is safe even for money calls). */
    void PlayerGet(const FString& Path, FInvoResultCallback Done);
    void PlayerPost(const FString& Path, TSharedPtr<FJsonObject> Body, FInvoResultCallback Done);
    void RefreshToken(TFunction<void(bool)> Done);

    /** Commerce routing: the sandbox key straight to INVO, or the game server with the player token. */
    bool CommerceRoute(TSharedPtr<FInvoHttp>& OutHttp, TMap<FString, FString>& OutAuth, FInvoError& OutError);
    void CommerceGet(const FString& Path, FInvoResultCallback Done);
    void CommercePost(const FString& Path, TSharedPtr<FJsonObject> Body, bool bIdempotent, FInvoResultCallback Done);

    /** Fires OnRequestFailed for failures, then the caller's callback. Every *Native entry point wraps once. */
    FInvoResultCallback WrapNative(FInvoResultCallback Done);

    void OpenCheckoutUrl(const FInvoResult& Result, FInvoResultCallback Done);
    bool RequireActivePlayer(FInvoResultCallback& Done, bool bNeedPhone);
};
