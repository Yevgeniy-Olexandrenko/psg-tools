#pragma once
#include <functional>
#include <type_traits>
#include <utility>

// Properties in the style of C#: they read and write as a plain member of type T,
// through a getter and a setter. These refer to a member (or 'this') of the owner,
// so a property is never copied: the owner defines its own copy constructor, and
// an assignment between properties passes the value.

template <typename T>
class Property
{
public:
    using Getter = std::function<T()>;
    using Setter = std::function<void(const T&)>;

    explicit Property(T& value)
        : m_getter([&value]() { return value; })
        , m_setter([&value](const T& val) { value = val; })
    {}

    Property(Getter getter, Setter setter)
        : m_getter(std::move(getter))
        , m_setter(std::move(setter))
    {}

    Property(T& value, Getter getter)
        : m_getter(std::move(getter))
        , m_setter([&value](const T& val) { value = val; })
    {}

    Property(T& value, Setter setter)
        : m_getter([&value]() { return value; })
        , m_setter(std::move(setter))
    {}

    Property(const Property& other) = delete;

    Property& operator=(const Property& other) { m_setter(other); return *this; }
    Property& operator=(const T& value) { m_setter(value); return *this; }

    operator T() const { return m_getter(); }

    // An enum class also casts to a number, but only explicitly: int(property).
    // Not to bool: 'if (property)' must not compile.
    template <typename N, typename = std::enable_if_t<
        std::is_enum_v<T> && std::is_arithmetic_v<N> && !std::is_same_v<N, bool>>>
    explicit operator N() const { return static_cast<N>(m_getter()); }

private:
    Getter m_getter;
    Setter m_setter;
};

template <typename T>
class ReadOnlyProperty
{
public:
    using Getter = typename Property<T>::Getter;

    explicit ReadOnlyProperty(T& value)
        : m_getter([&value]() { return value; })
    {}

    explicit ReadOnlyProperty(Getter getter)
        : m_getter(std::move(getter))
    {}

    ReadOnlyProperty(const ReadOnlyProperty& other) = delete;
    ReadOnlyProperty& operator=(const ReadOnlyProperty& other) = delete;

    operator T() const { return m_getter(); }

    // see Property
    template <typename N, typename = std::enable_if_t<
        std::is_enum_v<T> && std::is_arithmetic_v<N> && !std::is_same_v<N, bool>>>
    explicit operator N() const { return static_cast<N>(m_getter()); }

private:
    Getter m_getter;
};

template <typename T>
class WriteOnlyProperty
{
public:
    using Setter = typename Property<T>::Setter;

    explicit WriteOnlyProperty(T& value)
        : m_setter([&value](const T& val) { value = val; })
    {}

    explicit WriteOnlyProperty(Setter setter)
        : m_setter(std::move(setter))
    {}

    WriteOnlyProperty(const WriteOnlyProperty& other) = delete;
    WriteOnlyProperty& operator=(const WriteOnlyProperty& other) = delete;

    // takes the other properties too: they convert to T
    WriteOnlyProperty& operator=(const T& value) { m_setter(value); return *this; }

private:
    Setter m_setter;
};
