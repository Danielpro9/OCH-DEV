#pragma once

#include <cstddef>

// dynamic_cast<To *>(p) remembered by p's vtable pointer, for casts made
// every frame or every chunk lookup on the same few objects (the world's
// chunk provider, its loader, the player). Under the Itanium C++ ABI (GCC on
// every platform here) the vtable pointer of a polymorphic subobject
// identifies the complete object's dynamic type and which subobject it is,
// and the cast's result depends on nothing else: either null, or p moved by
// an offset fixed for that pair. So a memo of (vtable pointer -> offset or
// null) gives exactly what the cast gives, for any object of that type, also
// one built later at the address of a deleted one. A failed cast walks the
// whole class hierarchy comparing type names as strings on ARM EABI; these
// were ~22 casts a frame on the DS (emulator call-site counts, U20).
//
// One memo per call site (a function-local static: constant-initialised, no
// guard), one entry: these sites see one dynamic type at a time.
template <class To>
struct CastMemo
{
	const void *vptr;
	std::ptrdiff_t delta;
	bool ok;

	template <class From>
	To *cast(From *p)
	{
		if (p == nullptr)
			return nullptr;
		// The vtable pointer, at offset 0 of any polymorphic subobject; read
		// as may_alias, it is not a C++ object of type void *.
		typedef const void *__attribute__((may_alias)) VtablePtr;
		const void *const v = *reinterpret_cast<const VtablePtr *>(p);
		if (v != vptr)
		{
			To *const r = dynamic_cast<To *>(p);
			ok = r != nullptr;
			delta = ok ? reinterpret_cast<const char *>(r) - reinterpret_cast<const char *>(p) : 0;
			vptr = v;
			return r;
		}
		return ok ? reinterpret_cast<To *>(reinterpret_cast<char *>(p) + delta) : nullptr;
	}
};

// CAST_MEMO(To, p): dynamic_cast<To *>(p) through a memo of its own.
#define CAST_MEMO(To, p) ([](auto *castMemoSource) -> To * { \
	static CastMemo<To> castMemo{}; \
	return castMemo.cast(castMemoSource); }(p))
