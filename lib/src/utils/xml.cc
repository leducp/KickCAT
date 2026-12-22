#include "kickcat/utils/xml.h"
#include "kickcat/utils/xsd.h"

#include <utility>

using namespace tinyxml2;

namespace kickcat::xml
{
    namespace
    {
        class XmlErrorCategory : public std::error_category
        {
        public:
            char const* name() const noexcept override
            {
                return "kickcat.xml";
            }

            std::string message(int ev) const override
            {
                switch (static_cast<Error>(ev))
                {
                    case Error::missing_element: { return "missing mandatory element"; }
                    case Error::invalid_value:   { return "invalid value";             }
                    case Error::unsupported:     { return "not supported";             }
                    case Error::malformed_xml:   { return "malformed XML";             }
                }
                return "unknown xml error (" + std::to_string(ev) + ")";
            }
        };
    }

    std::error_category const& xml_error_category()
    {
        static XmlErrorCategory category;
        return category;
    }

    std::error_code make_error_code(Error e)
    {
        return {static_cast<int>(e), xml_error_category()};
    }

    Failure::Failure(std::error_code code, std::string const& what)
        : std::invalid_argument(what)
        , code_(code)
    { }

    std::string pathOf(XMLElement const* elem)
    {
        std::string path;
        for (XMLNode const* node = elem; (node != nullptr) and (node->ToElement() != nullptr); node = node->Parent())
        {
            XMLElement const* e = node->ToElement();
            std::string part = e->Name();

            int index = 0;
            for (XMLElement const* s = e->PreviousSiblingElement(e->Name()); s != nullptr; s = s->PreviousSiblingElement(e->Name()))
            {
                ++index;
            }
            if ((index > 0) or (e->NextSiblingElement(e->Name()) != nullptr))
            {
                part += "[" + std::to_string(index) + "]";
            }

            if (path.empty())
            {
                path = part;
            }
            else
            {
                path = part + "/" + path;
            }
        }
        return path;
    }

    void fail(XMLElement const* where, std::string const& what, Error why)
    {
        throw Failure(why, what + " in " + pathOf(where));
    }

    XMLElement* require(XMLElement* parent, char const* name)
    {
        XMLElement* child = parent->FirstChildElement(name);
        if (child == nullptr)
        {
            fail(parent, std::string{"missing mandatory <"} + name + ">", Error::missing_element);
        }
        return child;
    }

    std::string textOf(XMLElement const* elem)
    {
        std::string out;
        for (XMLNode const* node = elem->FirstChild(); node != nullptr; node = node->NextSibling())
        {
            if (XMLText const* text = node->ToText())
            {
                out += text->Value();
            }
        }
        return std::string{xsd::trim(out)};
    }

    std::string optionalText(XMLElement const* parent, char const* name)
    {
        XMLElement const* child = parent->FirstChildElement(name);
        if (child == nullptr)
        {
            return {};
        }
        return textOf(child);
    }

    std::string requireText(XMLElement* parent, char const* name)
    {
        XMLElement* child = require(parent, name);
        std::string text = textOf(child);
        if (text.empty())
        {
            fail(child, std::string{"empty <"} + name + ">");
        }
        return text;
    }

    std::optional<std::string> attributeOf(XMLElement const* elem, char const* name)
    {
        char const* raw = elem->Attribute(name);
        if (raw == nullptr)
        {
            return std::nullopt;
        }
        return std::string{xsd::trim(raw)};
    }

    int64_t parseInteger(XMLElement const* elem, std::string const& text)
    {
        result<int64_t> value = xsd::parseHexDec(text);
        if (value)
        {
            return *value;
        }
        if (value.error() == std::errc::result_out_of_range)
        {
            fail(elem, "numeric value '" + text + "' is out of range for 64 bits");
        }
        fail(elem, "invalid numeric value '" + text + "'");
    }

    bool parseBool(XMLElement const* elem, std::string const& text)
    {
        result<bool> value = xsd::parseBoolean(text);
        if (not value)
        {
            fail(elem, "invalid xs:boolean '" + text + "'");
        }
        return *value;
    }

    bool optionalBool(XMLElement const* parent, char const* name)
    {
        XMLElement const* child = parent->FirstChildElement(name);
        if (child == nullptr)
        {
            return false;
        }
        return parseBool(child, textOf(child));
    }

    bool boolAttribute(XMLElement const* elem, char const* name)
    {
        std::optional<std::string> raw = attributeOf(elem, name);
        if (not raw)
        {
            return false;
        }
        return withContext(std::string{"@"} + name, [&]()
        {
            return parseBool(elem, *raw);
        });
    }

    std::vector<uint8_t> hexBinary(XMLElement const* elem)
    {
        result<std::vector<uint8_t>> data = xsd::parseHexBinary(textOf(elem));
        if (not data)
        {
            fail(elem, "invalid xs:hexBinary: odd length or non-hex pair");
        }
        return std::move(*data);
    }
}
