#pragma once

#include "CoreMinimal.h"
#include "InvoTypes.h"

/**
 * An item sale without a known end, or one that is sold and not seen by the player yet, saved on the device before it is sent. A purchase whose answer
 * is lost may have been charged, so every new try has to be the same sale with the same ID: INVO
 * never charges one ID twice. One small JSON file per app, environment, player and item, in
 * Saved/InvoSDK/OpenSales. No key, no token and no email in it or in its name, only hashes.
 */
struct FInvoOpenSale
{
    FString Id; // the client_request_id
    FString App;
    FString Environment; // "test", "live" or "mock"
    FString Player; // hash of the email
    FString Item;
    FString UnitPrice;
    int32 Quantity = 1;
    /** At least one try was sent whose answer was unclear or never came. Set before each send. */
    bool bUnsure = false;
    int64 LastSent = 0; // UTC, seconds
    /** How often it was sent. An answer to a question from before the last try says nothing about that try. */
    int32 Tries = 0;
    /** Which sandbox key it was sent with (part of a hash), empty through a game server. */
    FString KeyTag;

    /** Sold, and only still here because the player has not seen it. Never an open sale: it is not sent again. */
    bool bSold = false;

    enum class EFound : uint8 { None, Open, Sold, Unreadable };

    static FString Hash(const FString& Text);
    FString File() const;

    /** Needs App, Environment, Player and Item. Fills in the rest only when it answers Open or Sold. */
    EFound Load();
    /** Writes a second file, reads it back, then swaps. False: not saved, so do not send. */
    bool Save() const;
    /** Marks it as sold on the device, unless another sale is saved there. */
    bool KeepAsSold() const;
    /** Whether the saved sale is still this one, with no newer try. Ask before changing it because of an answer. */
    bool IsStillSaved() const;
    /** Removes this sale, never another one that took its place, and never a file that can't be read. */
    void Remove() const;
    /** Keeps an unreadable file for support, out of the way. */
    bool MoveAside() const;

    FString TotalPrice() const;

private:
    bool Read(const FString& Path);
    bool IsSavedIn(const FString& Path) const;
};

/** What an answer to a purchase says about the sale. Decided by status, code and fields, never by words. */
enum class EInvoAnswer : uint8
{
    Sold,
    Over,           // refunded, cancelled or failed
    NotEnoughCoins, // nothing was sold, whatever happened before
    ClearNo,        // refused, and no earlier try is unsure: nothing was sold
    NotNow,         // first try refused for a passing reason (401, 403, 429, phone share): the sale stays, not unsure
    SaleOpen,       // the game server has another open sale of this item
    AskServer,      // INVO knows the ID but does not say how the sale stands
    Unclear
};

EInvoAnswer InvoReadPurchaseAnswer(const FInvoResult& Result, bool bWasUnsure);
/** Sold, Over or Unclear, from the status of an order. */
EInvoAnswer InvoReadOrderStatus(const FString& Status);
