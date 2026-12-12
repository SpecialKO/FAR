// SK_ComPtr / SK_ComQIPtr, copied from Special K's include/SpecialK/com_util.h
//   (header-only templates; FAR keeps its own copy, see the design doc)

#pragma once

#include <objbase.h>
#include <atlcomcli.h>
#include <comdef.h>
#include <array>
#include <gsl/pointers>

inline void _SK_ComQIPtrAssign2 (
    _Inout_opt_ gsl::not_null <IUnknown**> pp,
    _In_opt_                   IUnknown*   lp,
    _In_                       REFIID      riid )
{
    IUnknown* pTemp = *pp; // takes ownership

    if (lp == nullptr || FAILED (lp->QueryInterface (riid, (void **)pp.get ())))
        *pp = nullptr;

    if (pTemp)
        pTemp->Release ();
}


extern "C++"
{
  template <class T>
  void
  SK_COM_SafeRelease (T **ppT)
  {
    if (*ppT != nullptr)
    {
      IUnknown_AtomicRelease (
        reinterpret_cast <void **> (ppT)
      );
    }
  }

  template <class T>
  bool
  SK_COM_PromoteInterface ( T        **ppT,
                            IUnknown  *pPolymorph )
  {
    if (pPolymorph == nullptr)
      return false;

    SK_COM_SafeRelease (ppT);
                       *ppT =
     reinterpret_cast <T *> (
       pPolymorph
     );

    return
      ( *ppT == reinterpret_cast <T *> (pPolymorph) );
  }


template <class T>
class _NoAddRefReleaseOnSK_ComPtr : public T
{
public:
  virtual ~_NoAddRefReleaseOnSK_ComPtr (void) noexcept { };

  private:
    STDMETHOD_(ULONG, AddRef) (void) = 0;
    STDMETHOD_(ULONG, Release)(void) = 0;
};

#ifdef _ATL_USE_WINAPI_FAMILY_DESKTOP_APP

_Check_return_ inline HRESULT AtlSetChildSite (
          _Inout_     IUnknown *punkChild,
          _Inout_opt_ IUnknown *punkParent    )
{
  if (punkChild == nullptr)
    return E_POINTER;

  IObjectWithSite*
          pChildSite = nullptr;
  HRESULT hr         =
    punkChild->QueryInterface (__uuidof (IObjectWithSite), (void **)&pChildSite);

  if (SUCCEEDED(hr) && pChildSite != nullptr)
  {
    hr = pChildSite->SetSite (punkParent);
         pChildSite->Release ();
  }
  return hr;
}

#endif // _ATL_USE_WINAPI_FAMILY_DESKTOP_APP

//SK_ComPtrBase provides the basis for all other smart pointers
//The other smartpointers add their own constructors and operators
template <class T>
class SK_ComPtrBase
{
protected:
  SK_ComPtrBase (void) noexcept
  {
    p = nullptr;
  }
  SK_ComPtrBase (_Inout_opt_ T* lp)
  {
    p = lp;

    if (p != nullptr)
    {
        p->AddRef ();
    }
  }
  void Swap (SK_ComPtrBase& other) noexcept
  {
    T* pTemp =       p;
           p = other.p;
     other.p = pTemp;
  }

public:
  typedef T _PtrClass;

  ~SK_ComPtrBase (void)
  {
    if (p != nullptr)
        p->Release ();
  }
  operator T* (void) const noexcept
  {
    return p;
  }
  T& operator* (void) const
  {
    ATLENSURE (p != nullptr);
    return    *p;
  }
  //The assert on operator& usually indicates a bug.  If this is really
  //what is needed, however, take the address of the p member explicitly.
  T** operator& (void) noexcept
  {
    ATLASSERT (p == nullptr);
    return    &p;
  }
  _NoAddRefReleaseOnSK_ComPtr<T>* operator->(void) const noexcept
  {
    ATLASSERT (p != nullptr);
    return (_NoAddRefReleaseOnSK_ComPtr<T>*)p;
  }
  bool operator! (void) const noexcept
  {
    return (p == nullptr);
  }
  bool operator< (_In_opt_ T* pT) const noexcept
  {
    return p < pT;
  }
  bool operator!= (_In_opt_ T* pT) const noexcept
  {
    return !operator==(pT);
  }
  bool operator== (_In_opt_ T* pT) const noexcept
  {
    return p == pT;
  }

  // Release the interface and set to NULL
  void Release (void)
  {
    T*  pTemp = p;
    if (pTemp != nullptr)
    {
      p = NULL;

      pTemp->Release ();
    }
  }
  // Compare two objects for equivalence
  inline bool IsEqualObject (_Inout_opt_ IUnknown* pOther);

  // Attach to an existing interface (does not AddRef)
  void Attach (_In_opt_ T* p2)
  {
    if (p)
    {
      ULONG ref = 0;

      ref = p->Release ();

      (ref);
      // Attaching to the same object only works if duplicate references are being coalesced.  Otherwise
      // re-attaching will cause the pointer to be released and may cause a crash on a subsequent dereference.
      ATLASSERT(ref != 0 || p2 != p);
    }
    p = p2;
  }
  // Detach the interface (does not Release)
  T* Detach (void) noexcept
  {
    T* pt = p;
        p = nullptr;
    return pt;
  }
  _Check_return_ HRESULT CopyTo (_COM_Outptr_result_maybenull_ T** ppT)
  {
    ATLASSERT (ppT != nullptr);
    if (ppT == nullptr)
      return E_POINTER;

    *ppT = p;

    if (p)
    {
      p->AddRef ();
    }
    return S_OK;
  }
  _Check_return_ HRESULT SetSite (_Inout_opt_ IUnknown* punkParent)
  {
    return
      AtlSetChildSite (p, punkParent);
  }
  _Check_return_ HRESULT Advise (
   _Inout_       IUnknown *pUnk,
   _In_    const IID      &iid,
   _Out_         LPDWORD   pdw  )
  {
    return
      AtlAdvise (p, pUnk, iid, pdw);
  }
  _Check_return_ HRESULT CoCreateInstance            (
     _In_        REFCLSID  rclsid,
     _Inout_opt_ LPUNKNOWN pUnkOuter    = nullptr,
     _In_        DWORD     dwClsContext = CLSCTX_ALL )
  {
    ATLASSERT (p == nullptr);

    return
      ::CoCreateInstance (rclsid, pUnkOuter, dwClsContext, __uuidof(T), (void**)&p);
  }
#ifdef _ATL_USE_WINAPI_FAMILY_DESKTOP_APP
  _Check_return_  HRESULT CoCreateInstance            (
      _In_z_      LPCOLESTR szProgID,
      _Inout_opt_ LPUNKNOWN pUnkOuter    = nullptr,
      _In_        DWORD     dwClsContext = CLSCTX_ALL )
  {
    CLSID   clsid;
    HRESULT hr =
      CLSIDFromProgID (szProgID, &clsid);

    ATLASSERT (p == nullptr);

    if (SUCCEEDED (hr))
      hr = ::CoCreateInstance (clsid, pUnkOuter, dwClsContext, __uuidof(T), (void**)&p);

    return hr;
  }
#endif // _ATL_USE_WINAPI_FAMILY_DESKTOP_APP
  template <class Q>
  _Check_return_ HRESULT QueryInterface (_Outptr_ Q** pp) const
  {
    ATLASSERT (pp != NULL);

    HRESULT hr =
      p->QueryInterface (__uuidof (Q), (void **)pp);

    return hr;
  }
  T* p;
};

template <class T>
class SK_ComPtr : public
      SK_ComPtrBase <T>
{
public:
  SK_ComPtr (void) noexcept
  {
  }
  SK_ComPtr (_Inout_opt_ T* lp) :
          SK_ComPtrBase <T>(lp)
  {
  }
  SK_ComPtr (_Inout_ const SK_ComPtr     <T>& lp) :
                           SK_ComPtrBase <T> (lp.p)
  {
  }
  T* operator= (_Inout_opt_ T* lp)
  {
    if (*this != lp)
    {
      SK_ComPtr (lp).Swap (*this);
    }

    return *this;
  }
  template <typename Q>
  T* operator= (_Inout_ const SK_ComPtr <Q>& lp)
  {
    if (! this->IsEqualObject (lp))
    {
      _SK_ComQIPtrAssign2 ((IUnknown **)&this->p, lp, __uuidof (T));
    }
    return *this;
  }
  T* operator= (_Inout_ const SK_ComPtr <T>& lp)
  {
    if (*this != lp)
    {
      SK_ComPtr (lp).Swap (*this);
    }

    return *this;
  }
  SK_ComPtr (_Inout_ SK_ComPtr    <T>&& lp) :
                     SK_ComPtrBase<T> ()
  {
    lp.Swap (*this);
  }
  T* operator= (_Inout_ SK_ComPtr <T>&& lp)
  {
    if (*this != lp)
    {
      SK_ComPtr (
        static_cast <SK_ComPtr &&> (lp)
      ).Swap (*this);
    }

    return *this;
  }
};

//specialization for IDispatch
template <>
class SK_ComPtr <IDispatch> : public
  SK_ComPtrBase <IDispatch>
{
public:
  SK_ComPtr (void) noexcept
  {
  }
  SK_ComPtr (_Inout_opt_ IDispatch* lp) :
          SK_ComPtrBase <IDispatch>(lp)
  {
  }
  SK_ComPtr (_Inout_ const SK_ComPtr <IDispatch>& lp) :
      SK_ComPtrBase <IDispatch> (lp.p)
  {
  }
  IDispatch* operator= (_Inout_opt_ IDispatch* lp)
  {
    if (*this != lp)
    {
      SK_ComPtr (lp).Swap (*this);
    }

    return *this;
  }
  IDispatch* operator= (_Inout_ const SK_ComPtr <IDispatch>& lp)
  {
    if (*this != lp)
    {
      SK_ComPtr (lp).Swap (*this);
    }

    return *this;
  }
  SK_ComPtr (_Inout_ SK_ComPtr <IDispatch>&& lp) :
                 SK_ComPtrBase <IDispatch>()
  {
    this->p = lp.p;
              lp.p = nullptr;
  }
  IDispatch* operator= (_Inout_ SK_ComPtr <IDispatch>&& lp)
  {
    SK_ComPtr (
      static_cast <SK_ComPtr &&>(lp)
              ).Swap (*this);

    return *this;
  }
// IDispatch specific stuff
#ifdef _ATL_USE_WINAPI_FAMILY_DESKTOP_APP
  _Check_return_ HRESULT GetPropertyByName(
      _In_z_ LPCOLESTR lpsz,
      _Out_ VARIANT* pVar)
  {
    ATLASSERT (this->p);
    ATLASSERT (pVar);

    DISPID dwDispID;
    HRESULT hr =
      GetIDOfName (lpsz, &dwDispID);

    if (SUCCEEDED (hr))
      hr = GetProperty (dwDispID, pVar);

    return hr;
  }
  _Check_return_ HRESULT GetProperty (
           _In_  DISPID   dwDispID,
           _Out_ VARIANT *pVar       )
  {
    return
      GetProperty (this->p, dwDispID, pVar);
  }
  _Check_return_ HRESULT PutPropertyByName (
          _In_z_ LPCOLESTR lpsz,
          _In_   VARIANT   *pVar           )
  {
    ATLASSERT(this->p);
    ATLASSERT(pVar);

    DISPID  dwDispID;
    HRESULT hr =
      GetIDOfName (lpsz, &dwDispID);

    if (SUCCEEDED (hr))
      hr = PutProperty (dwDispID, pVar);

    return hr;
  }
  _Check_return_ HRESULT PutProperty (
            _In_ DISPID   dwDispID,
            _In_ VARIANT *pVar       )
  {
    return
      PutProperty (this->p, dwDispID, pVar);
  }
  _Check_return_ HRESULT GetIDOfName (
          _In_z_ LPCOLESTR lpsz,
          _Out_  DISPID    *pdispid  )
  {
    return
      this->p->GetIDsOfNames ( IID_NULL, const_cast <LPOLESTR *>(&lpsz),
                                 1, LOCALE_USER_DEFAULT, pdispid );
  }
  // Invoke a method by DISPID with no parameters
  _Check_return_ HRESULT Invoke0            (
       _In_      DISPID    dispid,
       _Out_opt_ VARIANT *pvarRet = nullptr )
  {
    DISPPARAMS dispparams =
      { nullptr, nullptr, 0, 0};

    return
      this->p->Invoke ( dispid, IID_NULL, LOCALE_USER_DEFAULT,
                          DISPATCH_METHOD, &dispparams, pvarRet,
                            NULL, NULL );
  }
  // Invoke a method by name with no parameters
  _Check_return_ HRESULT Invoke0              (
       _In_z_    LPCOLESTR lpszName,
       _Out_opt_ VARIANT   *pvarRet = nullptr )
  {
    HRESULT hr;
    DISPID dispid;

    hr =
      GetIDOfName (lpszName, &dispid);

    if (SUCCEEDED (hr))
      hr = Invoke0 (dispid, pvarRet);

    return hr;
  }
  // Invoke a method by DISPID with a single parameter
  _Check_return_ HRESULT Invoke1            (
       _In_      DISPID    dispid,
       _In_      VARIANT *pvarParam1,
       _Out_opt_ VARIANT *pvarRet = nullptr )
  {
    DISPPARAMS dispparams =
      { pvarParam1, nullptr, 1, 0};

    return
      this->p->Invoke ( dispid, IID_NULL, LOCALE_USER_DEFAULT,
                          DISPATCH_METHOD, &dispparams, pvarRet,
                            NULL, NULL );
  }
  // Invoke a method by name with a single parameter
  _Check_return_ HRESULT Invoke1              (
       _In_z_    LPCOLESTR lpszName,
       _In_      VARIANT   *pvarParam1,
       _Out_opt_ VARIANT   *pvarRet = nullptr )
  {
    DISPID  dispid;
    HRESULT hr =
      GetIDOfName (lpszName, &dispid);

    if (SUCCEEDED (hr))
        hr = Invoke1 (dispid, pvarParam1, pvarRet);

    return hr;
  }
  // Invoke a method by DISPID with two parameters
  _Check_return_ HRESULT Invoke2            (
       _In_      DISPID   dispid,
       _In_      VARIANT *pvarParam1,
       _In_      VARIANT *pvarParam2,
       _Out_opt_ VARIANT *pvarRet = nullptr ) ;
  // Invoke a method by name with two parameters
  _Check_return_ HRESULT Invoke2              (
       _In_z_    LPCOLESTR lpszName,
       _In_      VARIANT   *pvarParam1,
       _In_      VARIANT   *pvarParam2,
       _Out_opt_ VARIANT   *pvarRet = nullptr )
  {
    DISPID  dispid;
    HRESULT hr =
      GetIDOfName (lpszName, &dispid);

    if (SUCCEEDED (hr))
        hr = Invoke2 (dispid, pvarParam1, pvarParam2, pvarRet);

    return hr;
  }
  // Invoke a method by DISPID with N parameters
  _Check_return_ HRESULT InvokeN           (
      _In_      DISPID   dispid,
      _In_      VARIANT *pvarParams,
      _In_      int      nParams,
      _Out_opt_ VARIANT *pvarRet = nullptr )
  {
    DISPPARAMS
      dispparams =
      { pvarParams, nullptr, (unsigned int)nParams, 0 };

    return
      this->p->Invoke ( dispid, IID_NULL, LOCALE_USER_DEFAULT,
                         DISPATCH_METHOD, &dispparams, pvarRet,
                           nullptr, nullptr );
  }
  // Invoke a method by name with Nparameters
  _Check_return_ HRESULT InvokeN             (
      _In_z_    LPCOLESTR  lpszName,
      _In_      VARIANT   *pvarParams,
      _In_      int        nParams,
      _Out_opt_ VARIANT   *pvarRet = nullptr )
  {
    HRESULT hr;
    DISPID  dispid;

    hr =
      GetIDOfName (lpszName, &dispid);

    if (SUCCEEDED (hr))
      hr = InvokeN (dispid, pvarParams, nParams, pvarRet);

    return hr;
  }

  _Check_return_ static HRESULT PutProperty (
      _In_ IDispatch *pDispatch,
      _In_ DISPID     dwDispID,
      _In_ VARIANT   *pVar                  )
  {
    ATLASSERT (pDispatch);
    ATLASSERT (pVar != nullptr);

    if (pVar == nullptr)
      return E_POINTER;

    if (pDispatch == nullptr)
      return E_INVALIDARG;

    ATLTRACE (atlTraceCOM, 2, _T("CPropertyHelper::PutProperty\n"));

    DISPPARAMS dispparams = {
      nullptr, nullptr, 1, 1
    };         dispparams.rgvarg = pVar;

    DISPID dispidPut =
      DISPID_PROPERTYPUT;

    dispparams.rgdispidNamedArgs = &dispidPut;

    if ( pVar->vt == VT_UNKNOWN ||  pVar->vt == VT_DISPATCH ||
        (pVar->vt  & VT_ARRAY)  || (pVar->vt  & VT_BYREF) )
    {
      HRESULT hr =
        pDispatch->Invoke ( dwDispID, IID_NULL,
                              LOCALE_USER_DEFAULT, DISPATCH_PROPERTYPUTREF,
                                &dispparams, nullptr, nullptr, nullptr );
      if (SUCCEEDED (hr))
        return hr;
    }

    return
      pDispatch->Invoke ( dwDispID, IID_NULL,
                            LOCALE_USER_DEFAULT, DISPATCH_PROPERTYPUT,
                              &dispparams, nullptr, nullptr, nullptr );
  }

  _Check_return_ static HRESULT GetProperty (
      _In_  IDispatch *pDispatch,
      _In_  DISPID     dwDispID,
      _Out_ VARIANT   *pVar                 )
  {
    ATLASSERT (pDispatch);
    ATLASSERT (pVar != nullptr);

    if (pVar == nullptr)
      return E_POINTER;

    if (pDispatch == nullptr)
      return E_INVALIDARG;

    ATLTRACE (atlTraceCOM, 2, _T("CPropertyHelper::GetProperty\n"));

    DISPPARAMS dispparamsNoArgs = {
      nullptr, nullptr, 0, 0
    };

    return
      pDispatch->Invoke ( dwDispID, IID_NULL,
                            LOCALE_USER_DEFAULT, DISPATCH_PROPERTYGET,
                              &dispparamsNoArgs, pVar, nullptr, nullptr );
  }
#endif // _ATL_USE_WINAPI_FAMILY_DESKTOP_APP
};

template <class T>
inline bool SK_ComPtrBase<T>::IsEqualObject (_Inout_opt_ IUnknown* pOther)
{
  if (p == nullptr && pOther == nullptr)
    return true; // They are both NULL objects

  if (p == nullptr || pOther == nullptr)
    return false; // One is NULL the other is not

  if (pOther == p)
    return true;

  SK_ComPtr <IUnknown> punk1;
  SK_ComPtr <IUnknown> punk2;

  p->QueryInterface      (__uuidof (IUnknown), (void **)&punk1);
  pOther->QueryInterface (__uuidof (IUnknown), (void **)&punk2);

  return
    ( punk1 == punk2 );
}

template <class T, const IID* piid = &__uuidof(T)>
class SK_ComQIPtr : public
      SK_ComPtr <T>
{
public:
    SK_ComQIPtr (void) noexcept
    {
    }
    SK_ComQIPtr (decltype(__nullptr)) noexcept
    {
    }
    SK_ComQIPtr (_Inout_opt_ T* lp) :
                  SK_ComPtr <T>(lp)
    {
    }
    SK_ComQIPtr (_Inout_ const SK_ComQIPtr <T,piid>& lp) :
                               SK_ComPtr   <T>      (lp.p)
    {
    }
    SK_ComQIPtr (_Inout_opt_ IUnknown* lp)
    {
      if (lp != nullptr)
      {
        if (FAILED (lp->QueryInterface (*piid, (void **)&this->p)))
          this->p = nullptr;
      }
    }
    T* operator= (decltype (__nullptr))
    {
      SK_ComQIPtr (nullptr).Swap (*this);
      return nullptr;
    }
    T* operator= (_Inout_opt_ T* lp)
    {
      if (*this != lp)
      {
        SK_ComQIPtr (lp).Swap (*this);
      }
      return *this;
    }
    T* operator= (_Inout_ const SK_ComQIPtr <T,piid>& lp)
    {
      if (*this != lp)
      {
        SK_ComQIPtr (lp).Swap (*this);
      }
      return *this;
    }
    T* operator= (_Inout_opt_ IUnknown* lp)
    {
      if (*this != lp)
      {
        _SK_ComQIPtrAssign2 ((IUnknown **)&this->p, lp, *piid);
      }
      return *this;
    }
};

//Specialization to make it work
template<>
class SK_ComQIPtr <IUnknown, &IID_IUnknown> : public
      SK_ComPtr   <IUnknown>
{
public:
    SK_ComQIPtr (void) noexcept
    {
    }
    SK_ComQIPtr (_Inout_opt_ IUnknown* lp)
    {
      //Actually do a QI to get identity
      if (lp != NULL)
      {
        if (FAILED (lp->QueryInterface (__uuidof (IUnknown), (void **)&this->p)))
            this->p = NULL;
      }
    }
    SK_ComQIPtr (_Inout_ const SK_ComQIPtr <IUnknown,&IID_IUnknown>& lp) :
                               SK_ComPtr   <IUnknown>               (lp.p)
    {
    }

    IUnknown* operator= (_Inout_opt_ IUnknown* lp)
    {
      if (*this != lp)
      {
          //Actually do a QI to get identity
          _SK_ComQIPtrAssign2 ((IUnknown **)&this->p, lp, __uuidof (IUnknown));
      }

      return *this;
    }

    IUnknown* operator= (_Inout_ const SK_ComQIPtr <IUnknown,&IID_IUnknown>& lp)
    {
      if (*this != lp)
      {
        SK_ComQIPtr (lp).Swap (*this);
      }

      return *this;
    }
};

typedef SK_ComQIPtr<IDispatch, &__uuidof(IDispatch)> CComDispatchDriver;


} // extern "C++"

template <typename _Tp, size_t n> using SK_ComPtrArray = std::array <SK_ComPtr <_Tp>, n>;
