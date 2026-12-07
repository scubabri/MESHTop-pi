#pragma once
// The privacy rule, in one place the CoreScope client has to call before any socket:
// radio-only mode never contacts CoreScope, and demo mode does not either.
// Nothing from the companion radio is an argument here. The radio never reaches this function.
inline bool coreScopeBlocked(bool useCoreScope, bool demo) { return demo || !useCoreScope; }
