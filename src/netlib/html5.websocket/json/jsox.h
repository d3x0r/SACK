
#include <jsox_parser.h>

#ifdef __cplusplus
SACK_NAMESPACE namespace network { namespace jsox {
#endif

#if JSOX_EMITTER_WORKS
struct json_context_object_element
{
	enum JSON_ObjectElementTypes type;     // type of the element at this offset
	enum JSON_ObjectElementTypes content_type;     // type of the element at this offset
	size_t object_size;  // how big this element is.
	size_t offset;   // offset into the structure
	CTEXTSTR name; // name of this element in the object
	size_t count; // at offset, this number of these is there; (array)
	size_t count_offset; // at count_offset, is the number of elements that the pointer at this offset
	void (*user_formatter)(PVARTEXT pvt_output,CPOINTER msg_data);
	struct json_context_object *object;
};

struct json_context_object
{
	struct json_context *context;
	PLIST members;   // list of members of this object struct json_context_object_element *
	int is_array; // if set is an array format, otherwise is an object format.
	size_t object_size;
	size_t offset;
	struct json_context_object_flags
	{
		BIT_FIELD keep_phrase : 1;  // this is not a root object
		BIT_FIELD dynamic_size : 1;
	} flags;
	struct json_context_object *parent; 
};

struct json_context
{
	int levels;
	PVARTEXT pvt;
	PLIST object_types;
	int human_readable;
};
#endif

enum jsox_word_char_states {
	JSOX_WORD_POS_RESET = 0, // not in a keyword
	JSOX_WORD_POS_END,  // at end of a word, waiting for separator
	JSOX_WORD_POS_TRUE_1,
	JSOX_WORD_POS_TRUE_2,
	JSOX_WORD_POS_TRUE_3,
	//JSOX_WORD_POS_TRUE_4,
	JSOX_WORD_POS_FALSE_1, // 11
	JSOX_WORD_POS_FALSE_2,
	JSOX_WORD_POS_FALSE_3,
	JSOX_WORD_POS_FALSE_4,
	JSOX_WORD_POS_NULL_1, // 21  get u
	JSOX_WORD_POS_NULL_2, //  get l
	JSOX_WORD_POS_NULL_3, // 10 get l
	JSOX_WORD_POS_UNDEFINED_1,  // 31 
	JSOX_WORD_POS_UNDEFINED_2,
	JSOX_WORD_POS_UNDEFINED_3,
	JSOX_WORD_POS_UNDEFINED_4,
	JSOX_WORD_POS_UNDEFINED_5,
	JSOX_WORD_POS_UNDEFINED_6,
	JSOX_WORD_POS_UNDEFINED_7,
	JSOX_WORD_POS_UNDEFINED_8,
	//JSOX_WORD_POS_UNDEFINED_9, // instead of stepping to this value here, go to RESET
	JSOX_WORD_POS_NAN_1,  // 20
	JSOX_WORD_POS_NAN_2,  // 21
	//JSOX_WORD_POS_NAN_3,// instead of stepping to this value here, go to RESET
	JSOX_WORD_POS_INFINITY_1,
	JSOX_WORD_POS_INFINITY_2,
	JSOX_WORD_POS_INFINITY_3,
	JSOX_WORD_POS_INFINITY_4,
	JSOX_WORD_POS_INFINITY_5,
	JSOX_WORD_POS_INFINITY_6,
	JSOX_WORD_POS_INFINITY_7,
	//JSOX_WORD_POS_INFINITY_8,// instead of stepping to this value here, go to RESET
	JSOX_WORD_POS_FIELD, 
	JSOX_WORD_POS_AFTER_FIELD,  // 30
	JSOX_WORD_POS_DOT_OPERATOR, // 31
	JSOX_WORD_POS_PROPER_NAME, 
	JSOX_WORD_POS_AFTER_PROPER_NAME, 
	JSOX_WORD_POS_AFTER_GET,
	JSOX_WORD_POS_AFTER_SET,
	
	JSOX_WORD_POS_CLASS_NAME,  //36
	JSOX_WORD_POS_CLASS_VALUES, // 37
};

// How deeply an object or array used as an object key may nest.  A fixed depth
// keeps the parser allocation-free on this path; a key nested deeper than this
// is a parse error rather than a reallocation.
#define JSOX_MAX_COMPLEX_NAME_DEPTH 64

enum jsox_parse_context_modes {
	JSOX_CONTEXT_UNKNOWN = 0,
	JSOX_CONTEXT_IN_ARRAY = 1,
	//JSOX_CONTEXT_IN_OBJECT = 2,
	JSOX_CONTEXT_OBJECT_FIELD = 3, // in object, before ':'
	JSOX_CONTEXT_OBJECT_FIELD_VALUE = 4, // in object, after ':' before ','
	//JSOX_CONTEXT_CLASS_FIELD = 5,
	//JSOX_CONTEXT_CLASS_VALUE = 6,
	//JSOX_CONTEXT_CLASS_FIELD_VALUE = 7, // same as OBJECT_FIELD_VALUE; but within a CLASS_VALUE state
};

enum jsox_parse_object_context_modes {
	JSOX_OBJECT_CONTEXT_CLASS_NORMAL = 0, // normal object parsing behavior field:value
	JSOX_OBJECT_CONTEXT_CLASS_FIELD = 1,  // gathering a class defition - fields only
	JSOX_OBJECT_CONTEXT_CLASS_VALUE = 2,  // expanding a defined class - values only
};


/*
#define JSOX_RESET_VAL()  {  \
	val.value_type = JSOX_VALUE_UNSET; \
	val.contains = NULL;              \
	val._contains = NULL;             \
	val.name = NULL;                  \
	val.string = NULL;                \
	val.className = NULL;             \
	negative = FALSE; }
*/
#define JSOX_RESET_STATE_VAL()  {  \
	state->val.value_type = JSOX_VALUE_UNSET; \
	state->val.contains = NULL;              \
	state->val._contains = NULL;             \
	state->val.name = NULL;                  \
	state->val.string = NULL;                \
	state->val.className = NULL;             \
	state->completedString = FALSE;          \
	state->signPending = FALSE;              \
	state->negative = FALSE; }

struct jsox_input_buffer {
	char const * buf;      // prior input buffer
	size_t       size; // size of prior input buffer
	char const * pos;  // last position in _input if context closed before end of buffer
	LOGICAL      tempBuf;
};

struct jsox_output_buffer {
	char * buf;      // prior input buffer
	size_t  size; // size of prior input buffer
	char * pos;  // last position in _input if context closed before end of buffer
	LOGICAL      unusedTempBuf;
};

typedef struct jsox_input_buffer JSOX_PARSE_BUFFER, *PJSOX_PARSE_BUFFER;
#define MAXJSOX_PARSE_BUFFERSPERSET 128
DeclareSet( JSOX_PARSE_BUFFER );


struct jsox_class_field {
	char *name;
	size_t nameLen;
};

typedef struct jsox_class_field JSOX_CLASS_FIELD, *PJSOX_CLASS_FIELD;
#define MAXJSOX_CLASS_FIELDSPERSET 128
DeclareSet( JSOX_CLASS_FIELD );

struct jsox_class_type {
	char *name;
	size_t nameLen;
	PLIST fields;
};
typedef struct jsox_class_type JSOX_CLASS, *PJSOX_CLASS;
#define MAXJSOX_CLASSSPERSET 128
DeclareSet( JSOX_CLASS );

struct jsox_parse_context {
	enum jsox_parse_context_modes context;
	enum jsox_parse_object_context_modes objectContext;
	PDATALIST *elements;
	// whether the name parked here is an object or array used as the key, so the
	// flag comes back with it when this container closes
	LOGICAL bNameIsComplex;
	char *name;	
	size_t nameLen;	
	char *className;
	size_t classNameLen;
	struct jsox_value_container valState;
	//struct jsox_context_object *object;
	PJSOX_CLASS current_class;
	int current_class_item;
	int arrayType;
};
typedef struct jsox_parse_context JSOX_PARSE_CONTEXT, *PJSOX_PARSE_CONTEXT;
#define MAXJSOX_PARSE_CONTEXTSPERSET 128
DeclareSet( JSOX_PARSE_CONTEXT );


#ifndef JSON_PARSER_INCLUDED
typedef PLIST *PPLIST;
#define MAXPLISTSPERSET 256
DeclareSet( PLIST );

typedef PLINKSTACK *PPLINKSTACK;
#define MAXPLINKSTACKSPERSET 256
DeclareSet( PLINKSTACK );

typedef PLINKQUEUE *PPLINKQUEUE;
#define MAXPLINKQUEUESPERSET 256
DeclareSet( PLINKQUEUE );

typedef PDATALIST *PPDATALIST;
#define MAXPDATALISTSPERSET 8192
DeclareSet( PDATALIST );
#endif

// this is the stack state that can be saved between parsing for streaming.
struct jsox_parse_state {
	//TEXTRUNE c;
	PDATALIST *elements;
	PLINKSTACK *outBuffers; // 
	PLINKQUEUE *outQueue; // matches input queue
	PLIST *outValBuffers;
	//TEXTSTR mOut;// = NewArray( char, msglen );

	size_t line;
	size_t col;
	size_t n; // character index;
	//size_t _n = 0; // character index; (restore1)
	enum jsox_word_char_states word;
	LOGICAL status;
	LOGICAL negative;
	// A '+' or '-' has been consumed and its number has not started yet.  The sign
	// belongs to the literal, so nothing may come between them -- "+ 8" is a sign
	// with no number followed by a second value, which is an expression, not JSOX.
	LOGICAL signPending;
	LOGICAL literalString;

	PLINKSTACK *context_stack;

	PLIST classes;
	// The same classes, indexed by name, so defining one does not scan every class
	// already defined -- see jsox_find_class().  Open addressing; a NULL slot ends a
	// probe and JSOX_CLASS_INDEX_DELETED continues it.  classIndexSize is a power of
	// two, or 0 before the first class is defined; classIndexUsed counts live entries
	// and tombstones together, which is what the load factor has to be measured on.
	PJSOX_CLASS *classIndex;
	size_t classIndexSize;
	size_t classIndexUsed;   // live entries plus tombstones -- what the load factor is
	size_t classIndexLive;   // live entries alone -- what the next table is sized from
	PJSOX_CLASS current_class;
	int current_class_item;
	int arrayType;
	int allowRedefinition;

	LOGICAL first_token;
	PJSOX_PARSE_CONTEXT context;
	enum jsox_parse_context_modes parse_context;
	enum jsox_parse_object_context_modes objectContext;
	struct jsox_value_container val;
	int comment;
	TEXTRUNE operatorAccum;

	PLINKQUEUE *inBuffers;
	//char const * input;     // current input buffer start
	//char const * msg_input; // current input buffer position (incremented while reading)

	LOGICAL completed;
	LOGICAL complete_at_end;
	LOGICAL gatheringString;
	LOGICAL completedString;
	TEXTRUNE gatheringStringFirstChar;
	TEXTRUNE gatheringCodeLastChar; 
	int codeDepth; /* string overload with code */
	LOGICAL gatheringNumber;

	// An object or array used as an object key: `map{{id:1}:x}`.  The opening
	// bracket is the quote and its matching close the mate, with nesting counted
	// and strings and comments stepped over, so `map{/*}*/{a:1}:2}` and
	// `map{{a:1/*}*/}:2}` both read.  The key's text is collected the way a field
	// name is -- into val.string, so it is relocated with everything else when an
	// output buffer has to grow across a write() -- and handed to the consumer at
	// the ':' with bNameIsComplex set.
	LOGICAL gatheringComplexName;  // inside the brackets now
	LOGICAL nameIsComplex;         // collected, waiting for its ':'
	// the closers still owed, innermost last; a '}' closes only a '{'
	int complexNameDepth;
	char complexNameClose[JSOX_MAX_COMPLEX_NAME_DEPTH];
	TEXTRUNE complexNameQuote;     // 0, or the quote whose string is being stepped over
	LOGICAL complexNameEscape;
	int complexNameComment;        // 0 none, 1 saw '/', 2 in '//', 3 in '/*', 4 saw '*'

	LOGICAL numberExponent;
	LOGICAL numberFromHex;
	LOGICAL numberFromDate;
	// Where a date literal has got to, so a ':' joins it only while one still can.
	// ISO 8601 puts at most two colons in a time (hh:mm:ss) and one in a zone offset
	// (+hh:mm), and 'Z' closes the literal, so counting them says where the date ends
	// and -- in a tagged body -- the key separator begins.
	LOGICAL numberTimeStarted;
	int numberTimeColons;
	LOGICAL numberOffsetStarted;
	LOGICAL numberDateClosed;
	LOGICAL numberFromBigInt;

	PVARTEXT pvtError;
	LOGICAL fromHex;
	LOGICAL exponent;
	LOGICAL exponent_sign;
	LOGICAL exponent_digit;

	LOGICAL escape;
	LOGICAL cr_escaped;
	LOGICAL unicodeWide;
	LOGICAL stringUnicode;
	LOGICAL stringHex;
	TEXTRUNE hex_char;
	int hex_char_len;

	LOGICAL weakSpace;
	char runeText[8]; // UTF-8 of the code point named in the last error message

	PDATALIST root;
	//char *token_begin;


	PJSOX_CLASSSET  classPool;
	PJSOX_PARSE_CONTEXTSET parseContexts;
	PJSOX_CLASS_FIELDSET  class_fields;
	PJSOX_PARSE_BUFFERSET parseBuffers;

};
typedef struct jsox_parse_state JSOX_PARSE_STATE, *PJSOX_PARSE_STATE;
#define MAXJSOX_PARSE_STATESPERSET 32
DeclareSet( JSOX_PARSE_STATE );

struct jsox_parser_shared_data {
	LOGICAL initialized;
	CRITICALSECTION cs_states;
	struct jsox_parse_state *last_parse_state;
	PJSOX_PARSE_STATESET parseStates;
	PPLISTSET listSet;
	PPLINKSTACKSET linkStacks;
	PPLINKQUEUESET linkQueues;

	PPDATALISTSET dataLists;
	PLINKQUEUE elementDataLists;

	struct jsox_parse_state *_state; // static parsing state for simple message interface.
};
#ifndef JSOX_PARSER_MAIN_SOURCE
extern
#endif
struct jsox_parser_shared_data jxpsd;

void _jsox_dispose_message( PDATALIST *msg_data );


#ifdef __cplusplus
} } SACK_NAMESPACE_END
#endif


