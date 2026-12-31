#include "InvoSDKApiManager.h"
#include "InvoLibrary.h"
#include "HttpModule.h"
#include "Interfaces/IHttpResponse.h"
#include "Modules/ModuleManager.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

UInvoSDKApiManager* UInvoSDKApiManager::InvoRequest(
    UObject* WorldContextObject,
    const FString& BaseUrl,
    const FString& Endpoint,
    const TMap<FString, FString>& Headers,
    const FString& Body,
    EInvoHttpMethod Method)
{
    UInvoSDKApiManager* Node = NewObject<UInvoSDKApiManager>();
    Node->RequestBaseUrl = BaseUrl;
    Node->RequestEndpoint = Endpoint;
    Node->RequestHeaders = Headers;
    Node->RequestBody = Body;
    Node->RequestMethod = Method;
    // Keeps the node alive until it answers. Without it, a C++ caller that holds no reference can
    // lose the answer to the garbage collector.
    Node->RegisterWithGameInstance(WorldContextObject);
    return Node;
}

void UInvoSDKApiManager::Activate()
{
    const FString KeyProblem = UInvoLibrary::SecretKeyProblem(RequestBaseUrl + RequestEndpoint, RequestHeaders, RequestBody);
    if (!KeyProblem.IsEmpty())
    {
#if UE_BUILD_SHIPPING
        FJsonObjectWrapper NoJson;
        OnFail.Broadcast(KeyProblem, -1, false, NoJson);
        SetReadyToDestroy();
        return;
#else
        UE_LOG(LogTemp, Warning, TEXT("InvoSDK: this request carries an INVO secret key. It works in this build and is refused in a Shipping build. Call your own game server instead (UInvoSubsystem, Game Server URL)."));
#endif
    }

    if (!FModuleManager::Get().IsModuleLoaded("HTTP"))
    {
        FModuleManager::Get().LoadModule("HTTP");
    }

    FHttpModule& HttpModule = FHttpModule::Get();
    TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = HttpModule.CreateRequest();

    const FString FullUrl = RequestBaseUrl + RequestEndpoint;
    Request->SetURL(FullUrl);

    switch (RequestMethod)
    {
    case EInvoHttpMethod::GET:    Request->SetVerb(TEXT("GET")); break;
    case EInvoHttpMethod::POST:   Request->SetVerb(TEXT("POST")); break;
    case EInvoHttpMethod::PUT:    Request->SetVerb(TEXT("PUT")); break;
    case EInvoHttpMethod::DELETE: Request->SetVerb(TEXT("DELETE")); break;
    default: Request->SetVerb(TEXT("GET")); break;
    }

    bool bHasContentType = false;
    for (const auto& Pair : RequestHeaders)
    {
        if (Pair.Key.Equals(TEXT("Content-Type"), ESearchCase::IgnoreCase))
        {
            bHasContentType = true;
            break;
        }
    }
    if (!bHasContentType)
    {
        Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
    }

    for (const auto& Pair : RequestHeaders)
    {
        Request->SetHeader(Pair.Key, Pair.Value);
    }

    if (RequestMethod == EInvoHttpMethod::POST || RequestMethod == EInvoHttpMethod::PUT)
    {
        Request->SetContentAsString(RequestBody);
    }

    Request->OnProcessRequestComplete().BindUObject(this, &UInvoSDKApiManager::HandleResponse);

    if (!Request->ProcessRequest())
    {
        FJsonObjectWrapper EmptyJson;
        OnFail.Broadcast(TEXT("Failed to start HTTP request"), -1, false, EmptyJson);
        SetReadyToDestroy();
    }
}

void UInvoSDKApiManager::HandleResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bWasSuccessful)
{
    FString BodyString;
    int32 StatusCode = -1;
    FJsonObjectWrapper JsonWrapper;

    if (Response.IsValid())
    {
        StatusCode = Response->GetResponseCode();
        BodyString = Response->GetContentAsString();

        // Parse JSON into JsonWrapper
        TSharedPtr<FJsonObject> ParsedJson;
        TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(BodyString);
        if (FJsonSerializer::Deserialize(Reader, ParsedJson) && ParsedJson.IsValid())
        {
            JsonWrapper.JsonObject = ParsedJson;
        }
    }

    const bool bHttpOk = (StatusCode >= 200 && StatusCode < 300);
    if (bWasSuccessful && Response.IsValid() && bHttpOk)
    {
        // The status only: the answer can hold names, addresses and session tokens.
        UE_LOG(LogTemp, Log, TEXT("InvoSDK Request Success [%d]"), StatusCode);
        OnSuccess.Broadcast(BodyString, StatusCode, true, JsonWrapper);   // ✅ 4 args
    }
    else
    {
        const FString ErrorText = Response.IsValid() ? BodyString : TEXT("HTTP request failed (no response)");
        UE_LOG(LogTemp, Error, TEXT("InvoSDK Request Failed [%d]"), StatusCode);
        OnFail.Broadcast(ErrorText, StatusCode, false, JsonWrapper);      // ✅ 4 args
    }

    SetReadyToDestroy();
}


