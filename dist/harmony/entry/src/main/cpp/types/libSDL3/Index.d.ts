// Adapted from SDL b21ee37bbb6eeb37b76202403b7515e787d3a24a.
// Keep all FIVE arguments in sync with SDL_JS_ProvideArkTSObjects.
import { UIAbility, abilityAccessCtrl } from '@kit.AbilityKit';
import { i18n } from '@kit.LocalizationKit';
import { inputMethod } from '@kit.IMEKit';

export const provideArkTSObjects: (
  ability: UIAbility,
  atManager: abilityAccessCtrl.AtManager,
  system: typeof i18n.System,
  setPointerVisibleSync: (visible: boolean) => void,
  inputController: inputMethod.InputMethodController
) => void;
