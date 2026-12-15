#include <Uefi.h>

#include <Library/BaseMemoryLib.h>
#include <Library/BitmapLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/KeypadDeviceLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include <Protocol/MtkPmic.h>

// MediaTek MT6789 Hardware Keypad Matrix (kp@10010000)
#define KP_MEM1_OFFSET  0x04

STATIC MTK_PMIC_PROTOCOL    *mPmicProtocol = NULL;
STATIC EFI_PHYSICAL_ADDRESS  mKeypadBase   = 0;

typedef enum {
  KEY_TYPE_UNKNOWN,
  KEY_TYPE_PMIC_PWR,
  KEY_TYPE_PMIC_HOME,
  KEY_TYPE_KPD_MATRIX,
} KEY_TYPE;

typedef struct {
  KEY_CONTEXT EfiKeyContext;
  KEY_TYPE    Type;
  UINT32      BitMask;
} KEY_CONTEXT_PRIVATE;

STATIC UINTN gBitmapScanCodes[BITMAP_NUM_WORDS(0x18)]    = {0};
STATIC UINTN gBitmapUnicodeChars[BITMAP_NUM_WORDS(0x7f)] = {0};

STATIC EFI_KEY_DATA gKeyDataPowerDown      = {.Key = {.ScanCode = SCAN_RIGHT,}};
STATIC EFI_KEY_DATA gKeyDataPowerUp        = {.Key = {.ScanCode = SCAN_LEFT,}};
STATIC EFI_KEY_DATA gKeyDataPowerLongpress = {.Key = {.ScanCode = SCAN_ESC,}};

#define MS2NS(ms) (((UINT64)(ms)) * 1000000ULL)

STATIC
inline
VOID
KeySetState (
  UINT16  ScanCode,
  CHAR16  UnicodeChar,
  BOOLEAN Value)
{
  if (ScanCode && ScanCode < 0x18) {
    if (Value) {
      BitmapSet (gBitmapScanCodes, ScanCode);
    } else {
      BitmapClear (gBitmapScanCodes, ScanCode);
    }
  }

  if (UnicodeChar && UnicodeChar < 0x7f) {
    if (Value) {
      BitmapSet (gBitmapUnicodeChars, UnicodeChar);
    } else {
      BitmapClear (gBitmapUnicodeChars, UnicodeChar);
    }
  }
}

STATIC
inline
BOOLEAN
KeyGetState (
  UINT16 ScanCode,
  CHAR16 UnicodeChar)
{
  if (ScanCode && ScanCode < 0x18) {
    if (!BitmapTest (gBitmapScanCodes, ScanCode)) {
      return FALSE;
    }
  }

  if (UnicodeChar && UnicodeChar < 0x7f) {
    if (!BitmapTest (gBitmapUnicodeChars, UnicodeChar)) {
      return FALSE;
    }
  }

  return TRUE;
}

STATIC
inline
VOID
LibKeyInitializeKeyContext (KEY_CONTEXT *Context)
{
  SetMem (&Context->KeyData, sizeof (Context->KeyData), 0);

  Context->Time      = 0;
  Context->State     = KEYSTATE_RELEASED;
  Context->Repeat    = FALSE;
  Context->Longpress = FALSE;
}

STATIC
inline
VOID
LibKeyUpdateKeyStatus (
  KEY_CONTEXT       *Context,
  KEYPAD_RETURN_API *KeypadReturnApi,
  BOOLEAN            IsPressed,
  UINT64             Delta)
{
  KeySetState (Context->KeyData.Key.ScanCode, Context->KeyData.Key.UnicodeChar, IsPressed);
  Context->Time += Delta;

  switch (Context->State) {
    case KEYSTATE_RELEASED:
      if (IsPressed) {
        Context->Time  = 0;
        Context->State = KEYSTATE_PRESSED;
      }
      break;

    case KEYSTATE_PRESSED:
      if (IsPressed) {
        if (Context->Repeat && Context->Time >= MS2NS(100)) {
          KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &Context->KeyData);
          Context->Time   = 0;
          Context->Repeat = TRUE;
        } else if (!Context->Longpress && Context->Time >= MS2NS(500)) {
          if (Context->KeyData.Key.UnicodeChar == CHAR_CARRIAGE_RETURN) {
            if (KeyGetState (SCAN_DOWN, 0)) {
              KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &gKeyDataPowerDown);
            } else if (KeyGetState (SCAN_UP, 0)) {
              KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &gKeyDataPowerUp);
            } else {
              KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &gKeyDataPowerLongpress);
            }
          } else {
            if (!KeyGetState (0, CHAR_CARRIAGE_RETURN)) {
              KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &Context->KeyData);
              Context->Time   = 0;
              Context->Repeat = TRUE;
            }
          }
          Context->Longpress = TRUE;
        }
      } else {
        if (!Context->Longpress) {
          KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &Context->KeyData);
          Context->State = KEYSTATE_LONGPRESS_RELEASE;
        } else if (Context->Time >= MS2NS(10)) {
          Context->Time      = 0;
          Context->Repeat    = FALSE;
          Context->Longpress = FALSE;
          Context->State     = KEYSTATE_RELEASED;
        }
      }
      break;

    case KEYSTATE_LONGPRESS_RELEASE:
      Context->Time      = 0;
      Context->Repeat    = FALSE;
      Context->Longpress = FALSE;
      Context->State     = KEYSTATE_RELEASED;
      break;

    default:
      ASSERT (FALSE);
      break;
  }
}

STATIC KEY_CONTEXT_PRIVATE KeyContextVolumeUp;
STATIC KEY_CONTEXT_PRIVATE KeyContextVolumeDown;
STATIC KEY_CONTEXT_PRIVATE KeyContextPower;

STATIC KEY_CONTEXT_PRIVATE *KeyList[] = {
  &KeyContextVolumeUp,
  &KeyContextVolumeDown,
  &KeyContextPower
};

RETURN_STATUS
EFIAPI
KeypadDeviceConstructor (VOID)
{
  EFI_STATUS                   Status;
  EFI_MEMORY_REGION_DESCRIPTOR KeypadRegion;

  for (UINTN Index = 0; Index < ARRAY_SIZE (KeyList); Index++) {
    KeyList[Index]->Type    = KEY_TYPE_UNKNOWN;
    KeyList[Index]->BitMask = 0;
  }

  Status = gBS->LocateProtocol (&gMediaTekPmicProtocolGuid, NULL, (VOID **)&mPmicProtocol);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "KeypadDeviceLib: Failed to locate MTK PMIC Protocol: %r\n", Status));
    mPmicProtocol = NULL;
  }

  ZeroMem (&KeypadRegion, sizeof (KeypadRegion));
  Status = LocateMemoryRegionByName ("Keypad", &KeypadRegion);
  if (!EFI_ERROR (Status)) {
    mKeypadBase = KeypadRegion.Address;
  }

  // Universal MT6789 key bindings (no board-specific floating GPIO reads):
  // - Volume Up:   MT6789 HW keypad matrix KP_MEM1 bit 0 (active-low)
  // - Volume Down: PMIC MT6358/MT6366 HOMEKEY (or KP_MEM1 bit 1)
  // - Power:       PMIC MT6358/MT6366 PWRKEY
  KeyContextVolumeUp.Type      = KEY_TYPE_KPD_MATRIX;
  KeyContextVolumeUp.BitMask   = BIT0;

  KeyContextVolumeDown.Type    = KEY_TYPE_PMIC_HOME;
  KeyContextVolumeDown.BitMask = BIT1;

  KeyContextPower.Type         = KEY_TYPE_PMIC_PWR;
  KeyContextPower.BitMask      = 0;

  return RETURN_SUCCESS;
}

EFI_STATUS
EFIAPI
KeypadDeviceReset (KEYPAD_DEVICE_PROTOCOL *This)
{
  LibKeyInitializeKeyContext (&KeyContextVolumeUp.EfiKeyContext);
  KeyContextVolumeUp.EfiKeyContext.KeyData.Key.ScanCode = SCAN_UP;

  LibKeyInitializeKeyContext (&KeyContextVolumeDown.EfiKeyContext);
  KeyContextVolumeDown.EfiKeyContext.KeyData.Key.ScanCode = SCAN_DOWN;

  LibKeyInitializeKeyContext (&KeyContextPower.EfiKeyContext);
  KeyContextPower.EfiKeyContext.KeyData.Key.UnicodeChar = CHAR_CARRIAGE_RETURN;

  return EFI_SUCCESS;
}

EFI_STATUS
KeypadDeviceGetKeys (
  KEYPAD_DEVICE_PROTOCOL *This,
  KEYPAD_RETURN_API      *KeypadReturnApi,
  UINT64                  Delta)
{
  UINT16 KpMem1 = 0xFFFF;

  if (mKeypadBase != 0) {
    KpMem1 = MmioRead16 (mKeypadBase + KP_MEM1_OFFSET);
  }

  for (UINTN Index = 0; Index < ARRAY_SIZE (KeyList); Index++) {
    KEY_CONTEXT_PRIVATE *Context   = KeyList[Index];
    BOOLEAN              IsPressed = FALSE;

    switch (Context->Type) {
      case KEY_TYPE_PMIC_PWR:
        if (mPmicProtocol != NULL) {
          mPmicProtocol->PowerButtonPressed (&IsPressed);
        }
        break;

      case KEY_TYPE_PMIC_HOME:
        if (mPmicProtocol != NULL) {
          mPmicProtocol->HomeButtonPressed (&IsPressed);
        }
        if (!IsPressed && mKeypadBase != 0 && Context->BitMask != 0) {
          IsPressed = ((KpMem1 & Context->BitMask) == 0);
        }
        break;

      case KEY_TYPE_KPD_MATRIX:
        if (mKeypadBase != 0 && Context->BitMask != 0) {
          IsPressed = ((KpMem1 & Context->BitMask) == 0);
        }
        break;

      default:
        continue;
    }

    LibKeyUpdateKeyStatus (&Context->EfiKeyContext, KeypadReturnApi, IsPressed, Delta);
  }

  return EFI_SUCCESS;
}
