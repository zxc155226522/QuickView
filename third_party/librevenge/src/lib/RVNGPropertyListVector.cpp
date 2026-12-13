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
 * Copyright (C) 2005 Net Integration Technologies, Inc. (http://www.net-itech.com)
 * Copyright (C) 2006 Fridrich Strba (fridrich.strba@bluewin.ch)
 *
 * For minor contributions see the git repository.
 *
 * Alternatively, the contents of this file may be used under the terms
 * of the GNU Lesser General Public License Version 2.1 or later
 * (LGPLv2.1+), in which case the provisions of the LGPLv2.1+ are
 * applicable instead of those above.
 */

#include <librevenge/librevenge.h>
#include <utility>
#include <vector>

namespace librevenge
{

class RVNGPropertyListVectorImpl
{
public:
	RVNGPropertyListVectorImpl(const std::vector<RVNGPropertyList> &_vector) : m_vector(_vector) {}
	RVNGPropertyListVectorImpl() : m_vector() {}
	void append(const RVNGPropertyList &elem)
	{
		m_vector.push_back(elem);
	}
	unsigned long count() const
	{
		return m_vector.size();
	}
	bool empty() const
	{
		return m_vector.empty();
	}
	void clear()
	{
		m_vector.clear();
	}
	const RVNGPropertyList &operator[](unsigned long index) const
	{
		return m_vector[index];
	}
	std::vector<RVNGPropertyList> m_vector;
};

class RVNGPropertyListVectorIterImpl
{
public:
	RVNGPropertyListVectorIterImpl(std::vector<RVNGPropertyList> *vect) :
		m_vector(vect),
		m_iter(m_vector->begin()),
		m_imaginaryFirst(false) {}
	~RVNGPropertyListVectorIterImpl() {}
	void rewind()
	{
		m_iter = m_vector->begin();
		m_imaginaryFirst = true;
	}
	bool next()
	{
		if (!m_imaginaryFirst && m_iter != m_vector->end())
			++m_iter;
		m_imaginaryFirst = false;
		return (m_iter != m_vector->end());
	}
	bool last()
	{
		return (m_iter == m_vector->end());
	}
	const RVNGPropertyList &operator()() const
	{
		return (*m_iter);
	}

private:
	RVNGPropertyListVectorIterImpl(const RVNGPropertyListVectorIterImpl &);
	RVNGPropertyListVectorIterImpl &operator=(const RVNGPropertyListVectorIterImpl &);
	std::vector<RVNGPropertyList> *m_vector;
	std::vector<RVNGPropertyList>::iterator m_iter;
	bool m_imaginaryFirst;
};

RVNGPropertyListVector::RVNGPropertyListVector(const RVNGPropertyListVector &vect) :
	m_impl(new RVNGPropertyListVectorImpl(vect.impl()->m_vector))
{
}

RVNGPropertyListVector::RVNGPropertyListVector() :
	m_impl(new RVNGPropertyListVectorImpl)
{
}

RVNGPropertyListVector::~RVNGPropertyListVector()
{
	delete m_impl;
}

RVNGPropertyListVectorImpl *RVNGPropertyListVector::impl() const
{
	if (!m_impl)
		m_impl = new RVNGPropertyListVectorImpl();
	return m_impl;
}

RVNGPropertyListVector::RVNGPropertyListVector(RVNGPropertyListVector &&vect) noexcept :
	m_impl(vect.m_impl)
{
	vect.m_impl = 0;
}

int RVNGPropertyListVector::getInt() const
{
	return 0;
}

double RVNGPropertyListVector::getDouble() const
{
	return 0.0;
}

RVNGUnit RVNGPropertyListVector::getUnit() const
{
	return RVNG_UNIT_ERROR;
}

RVNGString RVNGPropertyListVector::getStr() const
{
	return RVNGString();
}

RVNGProperty *RVNGPropertyListVector::clone() const
{
	return new RVNGPropertyListVector(*this);
}

void RVNGPropertyListVector::append(const RVNGPropertyList &elem)
{
	impl()->append(elem);
}

void RVNGPropertyListVector::append(RVNGPropertyList &&elem)
{
	impl()->m_vector.push_back(std::move(elem));
}

void RVNGPropertyListVector::reserve(unsigned long count)
{
	impl()->m_vector.reserve((size_t)count);
}

RVNGPropertyList &RVNGPropertyListVector::operator[](unsigned long index)
{
	return impl()->m_vector[(size_t)index];
}

void RVNGPropertyListVector::append(const RVNGPropertyListVector &vec)
{
	std::vector<RVNGPropertyList> &other = vec.impl()->m_vector;
	impl()->m_vector.reserve(impl()->m_vector.size() + other.size());
	impl()->m_vector.insert(impl()->m_vector.end(), other.begin(), other.end());
}

unsigned long RVNGPropertyListVector::count() const
{
	return impl()->count();
}

bool RVNGPropertyListVector::empty() const
{
	return impl()->empty();
}

void RVNGPropertyListVector::clear()
{
	impl()->clear();
}

const RVNGPropertyList &RVNGPropertyListVector::operator[](unsigned long index) const
{
	return impl()->operator[](index);
}

RVNGPropertyListVector &RVNGPropertyListVector::operator=(const RVNGPropertyListVector &vect)
{
	impl()->m_vector = vect.impl()->m_vector;
	return *this;
}

RVNGPropertyListVector::Iter::Iter(const RVNGPropertyListVector &vect) :
	m_iterImpl(new RVNGPropertyListVectorIterImpl(&(vect.impl()->m_vector)))
{
}

RVNGString RVNGPropertyListVector::getPropString() const
{
	RVNGString propString;

	propString.append("(");
	RVNGPropertyListVector::Iter i(*this);

	if (!i.last())
	{
		propString.append("(");
		propString.append(i().getPropString());
		propString.append(")");

		for (; i.next();)
		{
			propString.append(", (");
			propString.append(i().getPropString());
			propString.append(")");
		}

	}
	propString.append(")");
	return propString;
}

RVNGPropertyListVector::Iter::~Iter()
{
	delete m_iterImpl;
}

void RVNGPropertyListVector::Iter::rewind()
{
	m_iterImpl->rewind();
}

bool RVNGPropertyListVector::Iter::next()
{
	return m_iterImpl->next();
}

bool RVNGPropertyListVector::Iter::last()
{
	return m_iterImpl->last();
}

const RVNGPropertyList &RVNGPropertyListVector::Iter::operator()() const
{
	return (*m_iterImpl)();
}

}

/* vim:set shiftwidth=4 softtabstop=4 noexpandtab: */
