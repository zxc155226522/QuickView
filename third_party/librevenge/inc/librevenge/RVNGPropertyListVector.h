/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: t; c-basic-offset: 4 -*- */
/* librevenge
 * Version: MPL 2.0 / LGPLv2.1+
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 *
 * Major Contributor(s):
 * Copyright (C) 2005 William Lachance (wrlach@gmail.com)
 * Copyright (C) 2006 Fridrich Strba (fridrich.strba@bluewin.ch)
 *
 * For minor contributions see the git repository.
 *
 * Alternatively, the contents of this file may be used under the terms
 * of the GNU Lesser General Public License Version 2.1 or later
 * (LGPLv2.1+), in which case the provisions of the LGPLv2.1+ are
 * applicable instead of those above.
 */

#ifndef RVNGPROPERTYLISTVECTOR_H
#define RVNGPROPERTYLISTVECTOR_H

#include "librevenge-api.h"

#include "RVNGPropertyList.h"

namespace librevenge
{

class RVNGPropertyListVectorImpl;
class RVNGPropertyListVectorIterImpl;

class REVENGE_API RVNGPropertyListVector : public RVNGProperty
{
public:
	RVNGPropertyListVector(const RVNGPropertyListVector &);
	RVNGPropertyListVector();
	RVNGPropertyListVector(RVNGPropertyListVector &&) noexcept;
	virtual ~RVNGPropertyListVector();

	// RVNGProperty methods
	int getInt() const;
	double getDouble() const;
	RVNGUnit getUnit() const;
	RVNGString getStr() const;
	RVNGProperty *clone() const;

	void append(const RVNGPropertyList &elem);
	void append(RVNGPropertyList &&elem);
	void reserve(unsigned long count);
	void append(const RVNGPropertyListVector &vec);
	unsigned long count() const;
	bool empty() const;
	void clear();
	const RVNGPropertyList &operator[](unsigned long index) const;
	RVNGPropertyList &operator[](unsigned long index);
	RVNGPropertyListVector &operator=(const RVNGPropertyListVector &vect);

	RVNGString getPropString() const;

	class REVENGE_API Iter
	{
	public:
		Iter(const RVNGPropertyListVector &vect);
		virtual ~Iter();
		void rewind();
		bool next();
		bool last();
		const RVNGPropertyList &operator()() const;

	private:
		RVNGPropertyListVectorIterImpl *m_iterImpl;
		Iter(const Iter &);
		Iter &operator=(const Iter &);
	};

	friend class RVNGPropertyListVector::Iter;

private:
	mutable RVNGPropertyListVectorImpl *m_impl;
	RVNGPropertyListVectorImpl *impl() const;
};

}

#endif /* RVNGPROPERTYLISTVECTOR_H */
/* vim:set shiftwidth=4 softtabstop=4 noexpandtab: */
