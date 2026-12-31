#include "InvoOpenSale.h"
#include "InvoLibrary.h"
#include "Containers/StringConv.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

FString FInvoOpenSale::Hash(const FString& Text)
{
    const FTCHARToUTF8 Bytes(*Text);
    return FMD5::HashBytes(reinterpret_cast<const uint8*>(Bytes.Get()), Bytes.Length());
}

FString FInvoOpenSale::File() const
{
    const FString Key = App + TEXT("\n") + Environment + TEXT("\n") + Player + TEXT("\n") + Item;
    return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("InvoSDK/OpenSales"), Hash(Key) + TEXT(".json"));
}

FInvoOpenSale::EFound FInvoOpenSale::Load()
{
    const FString Path = File();
    const bool bWhole = IFileManager::Get().FileExists(*Path);
    // Only the second file: the game stopped between the two steps of a swap. A half written one was never sent.
    const FString From = bWhole ? Path : Path + TEXT(".new");
    if (!IFileManager::Get().FileExists(*From))
    {
        return EFound::None;
    }
    if (!Read(From))
    {
        return bWhole ? EFound::Unreadable : EFound::None;
    }
    return bSold ? EFound::Sold : EFound::Open;
}

bool FInvoOpenSale::Save() const
{
    TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
    Json->SetStringField(TEXT("id"), Id);
    Json->SetStringField(TEXT("app"), App);
    Json->SetStringField(TEXT("environment"), Environment);
    Json->SetStringField(TEXT("player"), Player);
    Json->SetStringField(TEXT("item"), Item);
    Json->SetStringField(TEXT("unit_price"), UnitPrice);
    Json->SetNumberField(TEXT("quantity"), Quantity);
    Json->SetBoolField(TEXT("unsure"), bUnsure);
    Json->SetBoolField(TEXT("sold"), bSold);
    Json->SetNumberField(TEXT("last_sent"), static_cast<double>(LastSent));
    Json->SetNumberField(TEXT("tries"), Tries);
    Json->SetStringField(TEXT("key_tag"), KeyTag);
    FString Text;
    TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
    FJsonSerializer::Serialize(Json, Writer);

    const FString Path = File();
    const FString New = Path + TEXT(".new");
    return FFileHelper::SaveStringToFile(Text, *New, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM)
        && IsSavedIn(New) && IFileManager::Get().Move(*Path, *New, true) && IsSavedIn(Path);
}

bool FInvoOpenSale::IsStillSaved() const
{
    FInvoOpenSale Now = *this;
    const EFound Found = Now.Load();
    return (Found == EFound::Open || Found == EFound::Sold) && Now.bSold == bSold && Now.Id.Equals(Id, ESearchCase::CaseSensitive) && Now.Tries == Tries;
}

bool FInvoOpenSale::KeepAsSold() const
{
    FInvoOpenSale Now = *this;
    const EFound Found = Now.Load();
    if (Found == EFound::Unreadable || (Found != EFound::None && !Now.Id.Equals(Id, ESearchCase::CaseSensitive)))
    {
        return false;
    }
    Now = *this;
    Now.bSold = true;
    return Found == EFound::Sold || Now.Save();
}

void FInvoOpenSale::Remove() const
{
    FInvoOpenSale Now = *this;
    const EFound Found = Now.Load();
    if ((Found != EFound::Open && Found != EFound::Sold) || !Now.Id.Equals(Id, ESearchCase::CaseSensitive))
    {
        return;
    }
    // When this fails, the next purchase asks about this sale again. Nothing is charged twice.
    const FString Path = File();
    IFileManager::Get().Delete(*(Path + TEXT(".new")));
    IFileManager::Get().Delete(*Path);
}

bool FInvoOpenSale::MoveAside() const
{
    const FString Path = File();
    return IFileManager::Get().Move(*(Path + TEXT(".unreadable")), *Path, true);
}

FString FInvoOpenSale::TotalPrice() const
{
    return UInvoLibrary::FormatMoney(FCString::Atod(*UnitPrice) * Quantity);
}

bool FInvoOpenSale::IsSavedIn(const FString& Path) const
{
    FInvoOpenSale Saved = *this;
    return Saved.Read(Path) && Saved.Id.Equals(Id, ESearchCase::CaseSensitive) && Saved.bUnsure == bUnsure && Saved.bSold == bSold && Saved.LastSent == LastSent && Saved.Tries == Tries;
}

bool FInvoOpenSale::Read(const FString& Path)
{
    FString Text;
    TSharedPtr<FJsonObject> Json;
    if (!FFileHelper::LoadFileToString(Text, *Path))
    {
        return false;
    }
    TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Text);
    if (!FJsonSerializer::Deserialize(Reader, Json) || !Json.IsValid())
    {
        return false;
    }
    FString SavedId, SavedItem, SavedPrice, SavedTag;
    double SavedQuantity = 0, SavedSent = 0, SavedTries = 0;
    bool bSavedUnsure = false;
    if (!Json->TryGetStringField(TEXT("id"), SavedId) || SavedId.IsEmpty()
        || !Json->TryGetStringField(TEXT("item"), SavedItem) || !SavedItem.Equals(Item, ESearchCase::CaseSensitive)
        || !Json->TryGetStringField(TEXT("unit_price"), SavedPrice) || !UInvoLibrary::IsValidMoney(SavedPrice, UInvoLibrary::MaxItemPrice)
        || !Json->TryGetNumberField(TEXT("quantity"), SavedQuantity) || SavedQuantity < 1
        || !Json->TryGetBoolField(TEXT("unsure"), bSavedUnsure)
        || !Json->TryGetNumberField(TEXT("last_sent"), SavedSent)
        || !Json->TryGetNumberField(TEXT("tries"), SavedTries)
        || !Json->TryGetStringField(TEXT("key_tag"), SavedTag))
    {
        return false;
    }
    Id = SavedId;
    UnitPrice = SavedPrice;
    Quantity = static_cast<int32>(SavedQuantity);
    bUnsure = bSavedUnsure;
    bSold = false;
    Json->TryGetBoolField(TEXT("sold"), bSold);
    LastSent = static_cast<int64>(SavedSent);
    Tries = static_cast<int32>(SavedTries);
    KeyTag = SavedTag;
    return true;
}

EInvoAnswer InvoReadOrderStatus(const FString& Status)
{
    if (Status == TEXT("completed"))
    {
        return EInvoAnswer::Sold;
    }
    if (Status == TEXT("refunded") || Status == TEXT("cancelled") || Status == TEXT("failed"))
    {
        return EInvoAnswer::Over;
    }
    return EInvoAnswer::Unclear;
}

EInvoAnswer InvoReadPurchaseAnswer(const FInvoResult& Result, bool bWasUnsure)
{
    if (Result.bOk)
    {
        FString OrderId;
        Result.Object()->TryGetStringField(TEXT("order_id"), OrderId);
        return OrderId.IsEmpty() ? EInvoAnswer::Unclear : EInvoAnswer::Sold;
    }
    const FInvoError& E = Result.Error;
    const TSharedPtr<FJsonObject>& Body = E.Body.JsonObject;
    if (E.Status == 409 && E.Code == TEXT("DUPLICATE_REQUEST"))
    {
        const FString Status = UInvoLibrary::GetErrorBodyString(E, TEXT("original_status"));
        return Status.IsEmpty() ? EInvoAnswer::AskServer : InvoReadOrderStatus(Status);
    }
    // INVO looks for the ID once more, under the lock on the balance, before it says this.
    if (E.Status == 400 && Body.IsValid() && Body->HasField(TEXT("required_amount")))
    {
        return EInvoAnswer::NotEnoughCoins;
    }
    // Before the next check: a game server may answer this only for an ID that INVO never sold.
    // So this sale was not charged, also when an earlier try is unsure.
    if (E.Code == TEXT("SALE_OPEN"))
    {
        return EInvoAnswer::SaleOpen;
    }
    // An earlier try may have been charged: a refusal of this one says nothing about it.
    if (bWasUnsure)
    {
        return EInvoAnswer::Unclear;
    }
    if (E.Status == 401 || E.Status == 403 || E.Status == 429 || UInvoLibrary::IsPhoneShareApprovalRequired(E))
    {
        return EInvoAnswer::NotNow;
    }
    const bool bReason = !E.Code.IsEmpty() || (Body.IsValid() && (Body->HasField(TEXT("message")) || Body->HasField(TEXT("error"))));
    return E.Status >= 400 && E.Status < 500 && E.Status != 408 && E.Status != 409 && bReason ? EInvoAnswer::ClearNo : EInvoAnswer::Unclear;
}
