# family os: sys-host src/sdk/os.c (os.* L2 sync rows, layout os1) against the module's own nn::os code. All three arms
# run the kernel's sync SVCs on fd_osk.h's model kernel; thr plants the calling guest thread (TLS + 0x1F8). A wait the
# model never ends stops the case as outcome blk in every arm (compared up to there).
# fn <SDK export name> ret=<type> args=<generators> (fndiff.h, fd_osk.h)
fn _ZN2nn2os6detail36InternalCriticalSectionImplByHorizonC1Ev ret=void args=thr,ics
# (uncovered: _ZN2nn2os6detail36InternalCriticalSectionImplByHorizonC2Ev, the base-object constructor, resolves outside the module on ctoad (not-in-module at 0x7000339xxx); the C1 line is the tested constructor)
fn _ZN2nn2os6detail36InternalCriticalSectionImplByHorizon10InitializeEv ret=void args=thr,ics
fn _ZN2nn2os6detail36InternalCriticalSectionImplByHorizon5EnterEv ret=void args=thr,ics
fn _ZN2nn2os6detail36InternalCriticalSectionImplByHorizon5LeaveEv ret=void args=thr,ics
fn _ZN2nn2os6detail36InternalCriticalSectionImplByHorizon8TryEnterEv ret=bool args=thr,ics
fn _ZNK2nn2os6detail36InternalCriticalSectionImplByHorizon23IsLockedByCurrentThreadEv ret=bool args=thr,ics
fn _ZN2nn2os6detail38InternalConditionVariableImplByHorizonC1Ev ret=void args=thr,icv
# (uncovered: _ZN2nn2os6detail38InternalConditionVariableImplByHorizonC2Ev, the base-object constructor, resolves outside the module on ctoad (not-in-module at 0x7000339xxx); the C1 line is the tested constructor)
fn _ZN2nn2os6detail38InternalConditionVariableImplByHorizon10InitializeEv ret=void args=thr,icv
fn _ZN2nn2os6detail38InternalConditionVariableImplByHorizon6SignalEv ret=void args=thr,icv
fn _ZN2nn2os6detail38InternalConditionVariableImplByHorizon9BroadcastEv ret=void args=thr,icv
fn _ZN2nn2os6detail38InternalConditionVariableImplByHorizon4WaitEPNS1_23InternalCriticalSectionE ret=void args=thr,icv,ics
fn _ZN2nn2os6detail38InternalConditionVariableImplByHorizon9TimedWaitEPNS1_23InternalCriticalSectionERKNS1_13TimeoutHelperE ret=i32 args=thr,icv,ics,toh
fn _ZN2nn2os15InitializeMutexEPNS0_9MutexTypeEbi ret=void args=thr,mtx,bool,i32
fn _ZN2nn2os13FinalizeMutexEPNS0_9MutexTypeE ret=void args=thr,mtx
fn _ZN2nn2os9LockMutexEPNS0_9MutexTypeE ret=void args=thr,mtx
fn _ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE ret=void args=thr,mtx
fn _ZN2nn2os12TryLockMutexEPNS0_9MutexTypeE ret=bool args=thr,mtx
fn _ZN2nn2os28IsMutexLockedByCurrentThreadEPKNS0_9MutexTypeE ret=bool args=thr,mtx
fn _ZNSt3__119__libcpp_mutex_lockEPN2nn2os9MutexTypeE ret=i32 args=thr,mtx
fn _ZNSt3__121__libcpp_mutex_unlockEPN2nn2os9MutexTypeE ret=i32 args=thr,mtx
fn _ZNSt3__122__libcpp_mutex_destroyEPN2nn2os9MutexTypeE ret=i32 args=thr,mtx
fn _ZNSt3__129__libcpp_recursive_mutex_initEPN2nn2os9MutexTypeE ret=i32 args=thr,mtx
fn _ZNSt3__129__libcpp_recursive_mutex_lockEPN2nn2os9MutexTypeE ret=i32 args=thr,mtx
fn _ZNSt3__131__libcpp_recursive_mutex_unlockEPN2nn2os9MutexTypeE ret=i32 args=thr,mtx
fn _ZNSt3__132__libcpp_recursive_mutex_destroyEPN2nn2os9MutexTypeE ret=i32 args=thr,mtx
fn _ZNSt3__122__libcpp_mutex_trylockEPN2nn2os9MutexTypeE ret=bool args=thr,mtx
fn _ZNSt3__132__libcpp_recursive_mutex_trylockEPN2nn2os9MutexTypeE ret=bool args=thr,mtx
fn _ZN2nn2os27InitializeConditionVariableEPNS0_21ConditionVariableTypeE ret=void args=thr,cvt
fn _ZN2nn2os25FinalizeConditionVariableEPNS0_21ConditionVariableTypeE ret=void args=thr,cvt
fn _ZN2nn2os23SignalConditionVariableEPNS0_21ConditionVariableTypeE ret=void args=thr,cvt
fn _ZN2nn2os26BroadcastConditionVariableEPNS0_21ConditionVariableTypeE ret=void args=thr,cvt
fn _ZN2nn2os21WaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeE ret=void args=thr,cvt,mtx
fn _ZN2nn2os26TimedWaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeENS_8TimeSpanE ret=i32 args=thr,cvt,mtx,tspan
fn _ZN2nn2os12SdkMutexType10InitializeEv ret=void args=thr,ics
fn _ZN2nn2os12SdkMutexType4LockEv ret=void args=thr,ics
fn _ZN2nn2os12SdkMutexType6UnlockEv ret=void args=thr,ics
fn _ZN2nn2os12SdkMutexType7TryLockEv ret=bool args=thr,ics
fn _ZNK2nn2os12SdkMutexType23IsLockedByCurrentThreadEv ret=bool args=thr,ics
fn _ZN2nn2os21SdkRecursiveMutexType10InitializeEv ret=void args=thr,srm
fn _ZN2nn2os21SdkRecursiveMutexType4LockEv ret=void args=thr,srm
fn _ZN2nn2os21SdkRecursiveMutexType6UnlockEv ret=void args=thr,srm
fn _ZN2nn2os21SdkRecursiveMutexType7TryLockEv ret=bool args=thr,srm
fn _ZNK2nn2os21SdkRecursiveMutexType23IsLockedByCurrentThreadEv ret=bool args=thr,srm
fn _ZN2nn2os24SdkConditionVariableType4WaitERNS0_12SdkMutexTypeE ret=void args=thr,icv,ics
fn _ZN2nn2os24SdkConditionVariableType4WaitERNS0_21SdkRecursiveMutexTypeE ret=void args=thr,icv,srm
fn _ZN2nn2os24SdkConditionVariableType9TimedWaitERNS0_12SdkMutexTypeENS_8TimeSpanE ret=i32 args=thr,icv,ics,tspan
fn _ZN2nn2os24SdkConditionVariableType9TimedWaitERNS0_21SdkRecursiveMutexTypeENS_8TimeSpanE ret=i32 args=thr,icv,srm,tspan
fn _ZN2nn2os20InitializeLightEventEPNS0_14LightEventTypeEbNS0_14EventClearModeE ret=void args=thr,lev,bool,ecm
fn _ZN2nn2os18FinalizeLightEventEPNS0_14LightEventTypeE ret=void args=thr,lev
fn _ZN2nn2os16SignalLightEventEPNS0_14LightEventTypeE ret=void args=thr,lev
fn _ZN2nn2os6detail20SignalLightEventImplEPNS0_14LightEventTypeE ret=void args=thr,lev
fn _ZN2nn2os15ClearLightEventEPNS0_14LightEventTypeE ret=void args=thr,lev
fn _ZN2nn2os14WaitLightEventEPNS0_14LightEventTypeE ret=void args=thr,lev
fn _ZN2nn2os6detail18WaitLightEventImplEPNS0_14LightEventTypeE ret=void args=thr,lev
fn _ZN2nn2os17TryWaitLightEventEPNS0_14LightEventTypeE ret=bool args=thr,lev
fn _ZN2nn2os19TimedWaitLightEventEPNS0_14LightEventTypeENS_8TimeSpanE ret=bool args=thr,lev,tspan
fn _ZN2nn2os6detail23TimedWaitLightEventImplEPNS0_14LightEventTypeENS_8TimeSpanE ret=bool args=thr,lev,tspan
fn _ZN2nn2os17InitializeBarrierEPNS0_11BarrierTypeEi ret=void args=thr,bar,i32
fn _ZN2nn2os15FinalizeBarrierEPNS0_11BarrierTypeE ret=void args=thr,bar
fn _ZN2nn2os12AwaitBarrierEPNS0_11BarrierTypeE ret=void args=thr,bar
fn _ZN2nn2os20IsBarrierInitializedEPNS0_11BarrierTypeE ret=bool args=thr,bar
